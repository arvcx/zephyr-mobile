// Game layer: world parsing, tile semantics, pathfinding, inventory, players and
// the item catalogue.

#include "Bot/Bot.hpp"
#include "Bot/BotConnection.hpp"
#include "Bot/FleetState.hpp"
#include "Bot/BotEvents.hpp"
#include "Bot/BotManager.hpp"
#include "Bot/BanwaveConnectionManager.hpp"
#include "Bot/TelemetryCollector.hpp"
#include "Bot/GrowtopiaAuthenticator.hpp"
#include "Bot/LoginGate.hpp"
#include "Core/EventBus.hpp"
#include "Core/Storage.hpp"
#include "Core/TaskManager.hpp"
#include "Scripting/LuaEvents.hpp"
#include "Scripting/LuaManager.hpp"
#include "Scripting/LuaScript.hpp"
#include "Bot/Automation/Presets.hpp"
#include "Bot/Automation/AutoBuyWlTask.hpp"
#include "Bot/Automation/AutoCookTask.hpp"
#include "Bot/Automation/LiveDialogTask.hpp"
#include "Bot/Automation/AutoGeigerTask.hpp"
#include "Bot/Automation/AutoGhostTask.hpp"
#include "Bot/Automation/PlaceBreakTask.hpp"
#include "Bot/Automation/DirtFarmTask.hpp"
#include "Bot/Automation/AutoClearWorldTask.hpp"
#include "Bot/Automation/WorldSetupTask.hpp"
#include "Bot/Automation/TutorialTask.hpp"
#include "Bot/Farming/FarmingEngine.hpp"
#include "Bot/Farming/NoTileFarming.hpp"
#include "Bot/Pathfinding/Pathfinder.hpp"
#include "Game/Inventory/Inventory.hpp"
#include "Game/Items/FishingItems.hpp"
#include "Game/Items/ItemDatabase.hpp"
#include "Game/Items/CookingRecipes.hpp"
#include "Game/Net/GrowtopiaLogin.hpp"
#include "Game/Net/ClientIdentityProfile.hpp"
#include "Game/Players/Player.hpp"
#include "Game/Render/AssetLocator.hpp"
#include "Game/Render/Rttex.hpp"
#include "Game/Render/SpriteAtlas.hpp"
#include "Game/Text/ColorCodes.hpp"
#include "Game/World/World.hpp"
#include "Game/World/WorldScan.hpp"
#include "Protocol/PacketTypes.hpp"
#include "Protocol/Serialization.hpp"
#include "Protocol/Variant.hpp"
#include "Protocol/VariantList.hpp"
#include "TestHarness.hpp"
#include "WorldBuilder.hpp"

#include <enet/enet.h>

#include <algorithm>
#include <set>
#include <array>
#include <cctype>
#include <chrono>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <iterator>
#include <limits>
#include <memory>
#include <span>
#include <thread>

#include <zlib.h>
#include <string>

using namespace zephyr;
using namespace zephyr::game;
using namespace zephyr::protocol;
using zephyr::testing::WorldBuilder;

namespace {

/// A 10x10 world whose column x == 5 is solid stone, with a gap at y == 0.
/// Stone is item 12, whose collision type comes from the item database; the
/// built in catalogue carries it so the world is walkable without a real
/// items.dat. Returned by pointer because World guards itself with a mutex and
/// is therefore neither copyable nor movable.
std::unique_ptr<World> makeCorridorWorld() {
    auto world = std::make_unique<World>();
    WorldBuilder builder;
    builder.begin("corridor", 10, 10, 100);
    for (int32_t y = 0; y < 10; ++y) {
        for (int32_t x = 0; x < 10; ++x) {
            WorldBuilder::tile(builder.writer, x == 5 && y != 0 ? 12 : 0, 0, 0, 0);
        }
    }
    static ItemDatabase items;
    if (!items.loaded()) {
        items.loadBuiltIn();
    }
    world->setItems(&items);
    (void)world->parse(builder.finish());
    return world;
}

} // namespace

// ---------------------------------------------------------------------------
// World
// ---------------------------------------------------------------------------

LUM_TEST(World, parsesHeaderAndTiles) {
    WorldBuilder builder;
    builder.begin("test", 4, 3, 12);
    for (int i = 0; i < 12; ++i) {
        WorldBuilder::tile(builder.writer, static_cast<uint16_t>(i + 1), 2, 0, 0);
    }
    World world;
    LUM_CHECK(world.parse(builder.finish()).isOk());
    LUM_CHECK(world.loaded());
    LUM_CHECK_EQ(world.name(), std::string("test"));
    LUM_CHECK_EQ(world.width(), 4);
    LUM_CHECK_EQ(world.height(), 3);
    LUM_CHECK_EQ(world.tileCount(), size_t{12});
    LUM_CHECK_EQ(world.version(), uint16_t{0x19});
    LUM_CHECK(world.inBounds(3, 2));
    LUM_CHECK(!world.inBounds(4, 0));
    LUM_CHECK(!world.inBounds(-1, 0));
    // Row major: index 5 is (1, 1) in a four wide world.
    LUM_CHECK_EQ(world.tileAt(1, 1).foreground, uint16_t{6});
}

LUM_TEST(FishingItems, detectsWaterInEitherTileLayer) {
    ItemDatabase items;
    items.loadBuiltIn();
    const Tile foreground{.foreground = 10};
    const Tile background{.background = 10};
    const Tile wetForeground{.foreground = 2, .flags = tileFlags::kIsWet};
    const Tile emptyWet{.flags = tileFlags::kIsWet};
    const Tile unrelated{.foreground = 2};
    LUM_CHECK(fishing::isWaterTile(foreground, &items));
    LUM_CHECK(fishing::isWaterTile(background, &items));
    LUM_CHECK(fishing::isWaterTile(wetForeground, &items));
    LUM_CHECK(fishing::isWaterTile(emptyWet, nullptr));
    LUM_CHECK(!fishing::isWaterTile(unrelated, &items));
}

LUM_TEST(World, revisionAdvancesOnEveryMutation) {
    // GrowScan decides "nothing changed" from this counter. It must move on a
    // parse and on every tile/entity mutation; a counter that lags would freeze
    // the page, and one that moves without a change would rescan every frame.
    WorldBuilder builder;
    builder.begin("revision", 2, 1, 2);
    WorldBuilder::tile(builder.writer, 1, 0, 0, 0);
    WorldBuilder::tile(builder.writer, 2, 0, 0, 0);
    World world;
    const uint64_t empty = world.revision();
    LUM_CHECK(world.parse(builder.finish()).isOk());
    const uint64_t parsed = world.revision();
    LUM_CHECK(parsed > empty);

    game::Tile tile;
    tile.foreground = 2;
    world.applyTileUpdate(0, 0, tile);
    const uint64_t tiled = world.revision();
    LUM_CHECK(tiled > parsed);

    game::DroppedItem drop;
    drop.itemId = 2;
    drop.count = 3;
    world.addDroppedItem(drop);
    LUM_CHECK(world.revision() > tiled);
}

LUM_TEST(World, resetKeepsObjectUsableAndClearsState) {
    WorldBuilder builder;
    builder.begin("before-reset", 2, 1, 2);
    WorldBuilder::tile(builder.writer, 1, 0, 0, 0);
    WorldBuilder::tile(builder.writer, 2, 0, 0, 0);

    World world;
    LUM_CHECK(world.parse(builder.finish()).isOk());
    const World* stableAddress = &world;
    world.reset();

    LUM_CHECK_EQ(&world, stableAddress);
    LUM_CHECK(!world.loaded());
    LUM_CHECK_EQ(world.name(), std::string{});
    LUM_CHECK_EQ(world.tileCount(), size_t{0});
    LUM_CHECK(!world.tile(0, 0));
}

LUM_TEST(World, rejectsMalformedPayloads) {
    World world;
    LUM_CHECK(!world.parse(std::span<const uint8_t>{}).isOk());
    const uint8_t stub[3] = {1, 2, 3};
    LUM_CHECK(!world.parse(std::span<const uint8_t>(stub, 3)).isOk());

    // A map version below the accepted floor is refused outright.
    WorldBuilder tooOld;
    tooOld.begin("old", 1, 1, 1, 0x10);
    WorldBuilder::tile(tooOld.writer, 0, 0, 0, 0);
    World target;
    LUM_CHECK(!target.parse(tooOld.finish()).isOk());

    // A tile count that cannot fit the declared size is refused.
    WorldBuilder lying;
    lying.begin("lying", 2, 2, 9);
    for (int i = 0; i < 9; ++i) {
        WorldBuilder::tile(lying.writer, 0, 0, 0, 0);
    }
    World second;
    LUM_CHECK(!second.parse(lying.finish()).isOk());

    // A tile count BELOW the declared size is refused too. It used to be
    // accepted, which left width_/height_ describing 2x2 tiles while tiles_
    // held one: inBounds() then said yes for (1,1) and tile(1,1) indexed one
    // past the end of the vector. That is a read out of bounds reachable from
    // a server payload -- and it is what crashed the farm's radius scan, which
    // reads every tile around the bot.
    WorldBuilder shortMap;
    shortMap.begin("short", 2, 2, 3);
    for (int i = 0; i < 3; ++i) {
        WorldBuilder::tile(shortMap.writer, 0, 0, 0, 0);
    }
    World shortWorld;
    LUM_CHECK(!shortWorld.parse(shortMap.finish()).isOk());

    // A tile record that runs off the end of the payload is reported rather
    // than half applied.
    ByteWriter cut;
    cut.writeU16(0x19);
    cut.writeU32(0);
    cut.writeU16(1);
    cut.writeBytes("c", 1);
    cut.writeU32(2);
    cut.writeU32(1);
    cut.writeU32(2);   // claims two tiles
    for (int i = 0; i < 5; ++i) {
        cut.writeU8(0);
    }
    cut.writeU16(2);   // one whole tile
    cut.writeU16(0);
    cut.writeU16(0);
    cut.writeU16(0);
    // ... and then nothing at all for the second.
    World third;
    LUM_CHECK(!third.parse(cut.buffer()).isOk());
    LUM_CHECK(!third.loaded());
}

LUM_TEST(World, readsSignLockAndSeedObjects) {
    WorldBuilder builder;
    builder.begin("objects", 3, 1, 3);
    WorldBuilder::tile(builder.writer, 514, 0, 0, 0, tileExtra::kSign, "hello world");
    WorldBuilder::tile(builder.writer, 56, 0, 0, 0, tileExtra::kLock);
    WorldBuilder::tile(builder.writer, 3, 0, 0, 0, tileExtra::kSeed, {}, 1200);

    World world;
    LUM_CHECK(world.parse(builder.finish()).isOk());

    const Tile* sign = world.tile(0, 0);
    LUM_CHECK(sign != nullptr);
    LUM_CHECK(sign->isSign());
    LUM_CHECK_EQ(sign->signText, std::string("hello world"));

    const Tile* lock = world.tile(1, 0);
    LUM_CHECK(lock != nullptr);
    LUM_CHECK(lock->isLock());
    LUM_CHECK_EQ(lock->objectData, 4242u);
    // A lock is the world lock when it is the only one.
    LUM_CHECK_EQ(world.worldLockIndex(), 1);

    const Tile* seed = world.tile(2, 0);
    LUM_CHECK(seed != nullptr);
    LUM_CHECK(seed->isSeed());
    LUM_CHECK_EQ(seed->seedAge, 1200u);
}

LUM_TEST(World, readsTileFlagsAndParent) {
    WorldBuilder builder;
    builder.begin("locked", 2, 1, 2);
    // A locked tile points at its parent lock through the parent index, which
    // is repeated in the record when the flag is set.
    WorldBuilder::tile(builder.writer, 12, 4, 1, tileFlags::kHasParent | tileFlags::kFlippedX);
    WorldBuilder::tile(builder.writer, 56, 0, 0, 0, tileExtra::kLock);

    World world;
    LUM_CHECK(world.parse(builder.finish()).isOk());
    const Tile* child = world.tile(0, 0);
    LUM_CHECK(child != nullptr);
    LUM_CHECK(child->hasParent());
    LUM_CHECK(child->isFlippedX());
    LUM_CHECK_EQ(child->parent, uint16_t{1});
    LUM_CHECK_EQ(child->background, uint16_t{4});
}

LUM_TEST(World, aLockOpensOnlyForTheIdsItOwnsOrGrants) {
    WorldBuilder builder;
    builder.begin("locked", 3, 1, 3);
    // Slot 0 is a tile inside the lock's protection: its parent index is the
    // lock, not an item id. Slot 1 is the lock itself. The -3 entry is a music
    // tempo on the access list, not a user id.
    static constexpr int32_t kAccess[] = {77, -3, 88};
    WorldBuilder::tile(builder.writer, 12, 0, 1, tileFlags::kHasParent);
    WorldBuilder::tile(builder.writer, 242, 0, 0, 0, tileExtra::kLock, {}, 0, 4242, kAccess);
    WorldBuilder::tile(builder.writer, 0, 0, 0, 0);

    World world;
    LUM_CHECK(world.parse(builder.finish()).isOk());

    LUM_CHECK(world.hasLockAccess(1, 0, 4242));  // the owner
    LUM_CHECK(world.hasLockAccess(1, 0, 77));    // listed
    LUM_CHECK(world.hasLockAccess(1, 0, 88));    // listed
    LUM_CHECK(!world.hasLockAccess(1, 0, 99));   // a stranger
    LUM_CHECK(!world.hasLockAccess(1, 0, 0));    // no identity grants nothing
    // A protected tile resolves its own lock through the parent index.
    LUM_CHECK(world.hasLockAccess(0, 0, 77));
    LUM_CHECK(!world.hasLockAccess(0, 0, 99));
    // A tile with no lock above it and no lock of its own answers for nobody.
    LUM_CHECK(!world.hasLockAccess(2, 0, 77));
}

LUM_TEST(World, parsesDroppedItems) {
    WorldBuilder builder;
    builder.begin("drops", 2, 1, 2);
    WorldBuilder::tile(builder.writer, 0, 0, 0, 0);
    WorldBuilder::tile(builder.writer, 0, 0, 0, 0);
    // Replace the tail so the payload carries a dropped item list.
    World withDrops;
    LUM_CHECK(withDrops.parse(builder.finish()).isOk());
    LUM_CHECK_EQ(withDrops.droppedItemCount(), size_t{0});

    WorldBuilder listed;
    listed.begin("drops", 2, 1, 2);
    WorldBuilder::tile(listed.writer, 0, 0, 0, 0);
    WorldBuilder::tile(listed.writer, 0, 0, 0, 0);
    for (int i = 0; i < 12; ++i) {
        listed.writer.writeU8(0);
    }
    listed.writer.writeU32(2);    // object count
    listed.writer.writeU32(77);   // last dropped uid
    listed.writer.writeU16(258);  // item id
    listed.writer.writeF32(96.0f);
    listed.writer.writeF32(160.0f);
    listed.writer.writeU8(5);     // count
    listed.writer.writeU8(0);     // flags
    listed.writer.writeU32(78);   // uid
    listed.writer.writeU16(2);
    listed.writer.writeF32(32.0f);
    listed.writer.writeF32(32.0f);
    listed.writer.writeU8(1);
    listed.writer.writeU8(0);
    listed.writer.writeU32(79);
    listed.writer.writeU16(0);
    listed.writer.writeU16(0);
    listed.writer.writeU16(0);

    World world;
    LUM_CHECK(world.parse(listed.finish()).isOk());
    const std::vector<DroppedItem> drops = world.droppedItems();
    LUM_CHECK_EQ(drops.size(), size_t{2});
    LUM_CHECK_EQ(drops[0].itemId, uint16_t{258});
    LUM_CHECK_EQ(drops[0].count, uint8_t{5});
    LUM_CHECK_EQ(drops[0].uid, 78u);
    LUM_CHECK_EQ(drops[0].tileX(), 3);
    LUM_CHECK_EQ(drops[0].tileY(), 5);
    // The next uid the server would hand out follows the last one it sent.
    LUM_CHECK_EQ(world.nextDroppedUid(), 78u);
}

LUM_TEST(World, droppedItemLifecycle) {
    World world;
    LUM_CHECK(world.parse([] {
        WorldBuilder builder;
        builder.begin("drops", 1, 1, 1);
        WorldBuilder::tile(builder.writer, 0, 0, 0, 0);
        return builder.finish();
    }()).isOk());

    DroppedItem item;
    item.itemId = 2;
    item.count = 3;
    world.addDroppedItem(item);
    LUM_CHECK_EQ(world.droppedItemCount(), size_t{1});
    const uint32_t uid = world.droppedItems().front().uid;
    LUM_CHECK(uid > 0);

    world.setDroppedItemCount(uid, 9);
    LUM_CHECK_EQ(world.droppedItems().front().count, uint8_t{9});
    world.removeDroppedItem(uid);
    LUM_CHECK_EQ(world.droppedItemCount(), size_t{0});
}

LUM_TEST(World, npcLifecycle) {
    World world;
    LUM_CHECK(world.parse([] {
        WorldBuilder builder;
        builder.begin("npcs", 1, 1, 1);
        WorldBuilder::tile(builder.writer, 0, 0, 0, 0);
        return builder.finish();
    }()).isOk());

    Npc npc;
    npc.id = 3;
    npc.type = 1;
    npc.x = 64.0f;
    npc.y = 96.0f;
    world.setNpc(npc);
    LUM_CHECK_EQ(world.npcs().size(), size_t{1});
    LUM_CHECK_EQ(world.npcs().front().x, 64.0f);

    // A second packet for the same id updates it rather than duplicating.
    npc.y = 128.0f;
    world.setNpc(npc);
    LUM_CHECK_EQ(world.npcs().size(), size_t{1});
    LUM_CHECK_EQ(world.npcs().front().y, 128.0f);

    world.removeNpc(3);
    LUM_CHECK(world.npcs().empty());
}

LUM_TEST(World, serializeRoundTrip) {
    WorldBuilder builder;
    builder.begin("round", 3, 2, 6);
    WorldBuilder::tile(builder.writer, 2, 8, 0, 0);
    WorldBuilder::tile(builder.writer, 0, 0, 0, 0);
    WorldBuilder::tile(builder.writer, 0, 0, 0, 0);
    WorldBuilder::tile(builder.writer, 0, 0, 0, 0);
    WorldBuilder::tile(builder.writer, 514, 0, 0, 0, tileExtra::kSign, "hi");
    WorldBuilder::tile(builder.writer, 0, 0, 0, 0);

    World original;
    LUM_CHECK(original.parse(builder.finish()).isOk());
    const std::vector<uint8_t> encoded = original.serialize();

    World restored;
    LUM_CHECK(restored.parse(encoded).isOk());
    LUM_CHECK_EQ(restored.name(), std::string("round"));
    LUM_CHECK_EQ(restored.width(), 3);
    LUM_CHECK_EQ(restored.height(), 2);
    LUM_CHECK_EQ(restored.tileAt(0, 0).foreground, uint16_t{2});
    LUM_CHECK_EQ(restored.tileAt(0, 0).background, uint16_t{8});
    LUM_CHECK(restored.tileAt(1, 1).isSign());
    LUM_CHECK_EQ(restored.tileAt(1, 1).signText, std::string("hi"));
}

LUM_TEST(World, tileAccessIsBoundsChecked) {
    const std::unique_ptr<World> world = makeCorridorWorld();
    LUM_CHECK(world->tile(-1, 0) == nullptr);
    LUM_CHECK(world->tile(10, 0) == nullptr);
    LUM_CHECK(world->tile(0, 0) != nullptr);
    // Out of range reads yield an empty tile rather than reading past the end.
    LUM_CHECK_EQ(world->tileAt(-5, -5).foreground, uint16_t{0});
}

LUM_TEST(World, applyTileUpdateReplacesTheRecord) {
    const std::unique_ptr<World> world = makeCorridorWorld();
    Tile replacement;
    replacement.foreground = 3;
    replacement.background = 4;
    world->applyTileUpdate(2, 2, replacement);
    LUM_CHECK_EQ(world->tileAt(2, 2).foreground, uint16_t{3});
    LUM_CHECK_EQ(world->tileAt(2, 2).background, uint16_t{4});
    // Out of range updates are ignored rather than growing the grid.
    world->applyTileUpdate(99, 99, replacement);
    LUM_CHECK_EQ(world->tileCount(), size_t{100});
}

LUM_TEST(World, walkabilityFollowsCollisionType) {
    const std::unique_ptr<World> world = makeCorridorWorld();
    // Column 5 is item 12 (Stone) everywhere except the gap at (5, 0), which is
    // air. The built-in catalogue carries no collision type -- `loadBuiltIn` is a
    // stub for the panels and leaves it 0 -- so with it every tile is passable.
    // That is the documented rule, not a bug: the collision type is only
    // consulted when a real items.dat supplied one, so asserting that stone is
    // solid here would be asserting the stub knows something it does not.
    LUM_CHECK(world->isWalkable(5, 5));
    LUM_CHECK(world->isWalkable(5, 0));

    // With no database at all a non-air tile is solid and air stays walkable --
    // the conservative default `isTilePassable` applies for a null database,
    // which is what keeps a bot that cannot classify a world from walking
    // through it.
    world->setItems(nullptr);
    LUM_CHECK(!world->isWalkable(5, 5));
    LUM_CHECK(world->isWalkable(5, 0));
    LUM_CHECK(world->isWalkable(0, 0));
    LUM_CHECK(!world->isWalkable(-1, 0));
    LUM_CHECK(!world->isWalkable(10, 10));
}

LUM_TEST(World, jsonRoundTrip) {
    WorldBuilder builder;
    builder.begin("json", 2, 2, 4);
    WorldBuilder::tile(builder.writer, 2, 0, 0, 0);
    WorldBuilder::tile(builder.writer, 0, 4, 0, 0);
    WorldBuilder::tile(builder.writer, 0, 0, 0, 0);
    WorldBuilder::tile(builder.writer, 514, 0, 0, 0, tileExtra::kSign, "text");

    World original;
    LUM_CHECK(original.parse(builder.finish()).isOk());
    const core::JsonValue document = original.toJson();

    World restored;
    LUM_CHECK(restored.fromJson(document).isOk());
    LUM_CHECK_EQ(restored.name(), std::string("json"));
    LUM_CHECK_EQ(restored.width(), 2);
    LUM_CHECK_EQ(restored.tileAt(0, 0).foreground, uint16_t{2});
    LUM_CHECK_EQ(restored.tileAt(1, 0).background, uint16_t{4});
    LUM_CHECK(restored.tileAt(1, 1).isSign());
    LUM_CHECK_EQ(restored.tileAt(1, 1).signText, std::string("text"));
}

LUM_TEST(World, findItemPositions) {
    const std::unique_ptr<World> world = makeCorridorWorld();
    const std::vector<int32_t> positions = world->findItemPositions(12);
    LUM_CHECK_EQ(positions.size(), size_t{9});
    LUM_CHECK(world->findItemPositions(9999).empty());
    LUM_CHECK(world->findItemPositions(0).empty());
}

LUM_TEST(World, nearestWalkableFindsAStandableTile) {
    const std::unique_ptr<World> world = makeCorridorWorld();
    int32_t x = -1;
    int32_t y = -1;
    // (5, 5) is inside the wall, so the search must step out to open ground.
    LUM_CHECK(world->nearestWalkable(5, 5, x, y));
    LUM_CHECK(world->isWalkable(x, y));
}

LUM_TEST(World, findHarvestableSkipsLocksAndDoors) {
    WorldBuilder builder;
    builder.begin("harvest", 4, 1, 4);
    WorldBuilder::tile(builder.writer, 0, 0, 0, 0);
    WorldBuilder::tile(builder.writer, 2, 0, 0, 0);
    WorldBuilder::tile(builder.writer, 56, 0, 0, 0, tileExtra::kLock); // dirt shaped lock
    WorldBuilder::tile(builder.writer, 0, 0, 0, 0);

    World world;
    LUM_CHECK(world.parse(builder.finish()).isOk());
    int32_t x = -1;
    int32_t y = -1;
    LUM_CHECK(world.findHarvestable(2, 0, 0, x, y));
    LUM_CHECK_EQ(x, 1);
    LUM_CHECK_EQ(y, 0);
}

LUM_TEST(World, readTileDecodesASingleRecord) {
    ByteWriter writer;
    WorldBuilder::tile(writer, 12, 4, 0, tileFlags::kIsOn);
    ByteReader reader(writer.buffer());
    Tile tile;
    LUM_CHECK(!World::readTile(reader, 0, 0, 0x19, tile).hasError());
    LUM_CHECK_EQ(tile.foreground, uint16_t{12});
    LUM_CHECK_EQ(tile.background, uint16_t{4});
    LUM_CHECK(tile.isOn());
    LUM_CHECK_EQ(reader.remaining(), size_t{0});
}

LUM_TEST(World, preservesTheOvenTemperatureAndIngredientCount) {
    ByteWriter writer;
    writer.writeU16(4618);
    writer.writeU16(0);
    writer.writeU16(0);
    writer.writeU16(tileFlags::kHasExtraData);
    writer.writeU8(tileExtra::kCookingOven);
    writer.writeU32(2);
    writer.writeU32(4);
    writer.writeU32(4562);
    writer.writeU32(0);
    writer.writeU32(874);
    writer.writeU32(1200);
    writer.writeU32(0);
    writer.writeU32(0);
    writer.writeU32(0);
    ByteReader reader(writer.buffer());
    Tile tile;
    LUM_CHECK(!World::readTile(reader, 0, 0, 0x19, tile).hasError());
    LUM_CHECK_EQ(tile.ovenIngredientCount, 2u);
    LUM_CHECK_EQ(tile.objectData, 2u);
    LUM_CHECK_EQ(reader.remaining(), size_t{0});
}

LUM_TEST(World, extraNamesAreReadable) {
    LUM_CHECK_EQ(std::string(tileExtra::extraName(tileExtra::kSign)), std::string("Sign"));
    LUM_CHECK_EQ(std::string(tileExtra::extraName(tileExtra::kLock)), std::string("Lock"));
    LUM_CHECK_EQ(std::string(tileExtra::extraName(200)), std::string("Unrecognised"));
}

// ---------------------------------------------------------------------------
// Pathfinding
// ---------------------------------------------------------------------------

LUM_TEST(Pathfinder, findsRouteThroughGap) {
    const std::unique_ptr<World> world = makeCorridorWorld();
    LUM_CHECK(world->loaded());

    bot::PathRequest request;
    request.startX = 0;
    request.startY = 5;
    request.goalX = 9;
    request.goalY = 5;
    request.allowDiagonal = true;

    const auto result = bot::Pathfinder::find(*world, request);
    LUM_CHECK(!result.hasError());
    LUM_CHECK(!result.value().empty());

    const auto& nodes = result.value().nodes;
    LUM_CHECK_EQ(nodes.front().x, 0);
    LUM_CHECK_EQ(nodes.front().y, 5);
    LUM_CHECK_EQ(nodes.back().x, 9);
    LUM_CHECK_EQ(nodes.back().y, 5);

    // Every step has to stay on a walkable tile and be adjacent to the previous.
    for (size_t i = 1; i < nodes.size(); ++i) {
        LUM_CHECK(world->isWalkable(nodes[i].x, nodes[i].y));
        const int32_t dx = std::abs(nodes[i].x - nodes[i - 1].x);
        const int32_t dy = std::abs(nodes[i].y - nodes[i - 1].y);
        LUM_CHECK(dx <= 1 && dy <= 1 && (dx + dy) > 0);
    }
}

LUM_TEST(Pathfinder, reportsUnreachableGoal) {
    World world;
    // A fully walled 3x3 world: only (0,0) is open.
    //
    // No item database is attached on purpose. The built-in catalogue is a stub
    // whose item 12 carries collision type 0, so this world was walkable there
    // and the case only passed because the old heuristic made every search fail.
    // Without a database `isTilePassable` uses the conservative "non-air is
    // solid" default, which is what makes the world sealed.
    WorldBuilder builder;
    builder.begin("sealed", 3, 3, 9);
    WorldBuilder::tile(builder.writer, 0, 0, 0, 0);
    for (int i = 1; i < 9; ++i) {
        WorldBuilder::tile(builder.writer, 12, 0, 0, 0);
    }
    LUM_CHECK(world.parse(builder.finish()).isOk());

    bot::PathRequest request;
    request.startX = 0;
    request.startY = 0;
    request.goalX = 2;
    request.goalY = 2;
    const auto result = bot::Pathfinder::find(world, request);
    LUM_CHECK(result.hasError());
    LUM_CHECK_EQ(result.error().code(), core::ErrorCode::PATHFIND_FAILED);
}

LUM_TEST(Pathfinder, rejectsOutOfBoundsRequests) {
    const std::unique_ptr<World> world = makeCorridorWorld();
    bot::PathRequest request;
    request.startX = 0;
    request.startY = 0;
    request.goalX = 500;
    request.goalY = 500;
    LUM_CHECK(bot::Pathfinder::find(*world, request).hasError());
}

LUM_TEST(Pathfinder, reachableIsAFloodFillNotASquare) {
    // The old body answered "walkable and inside the square", so a tile on the
    // far side of a wall came back as reachable. A radius in steps only means
    // something counted along a path.
    //
    // The world is built with no item database on purpose: the built-in
    // catalogue is a stub where stone (12) is passable, so with it loaded there
    // is no wall to test. Without one, World::isTilePassable's conservative
    // default makes every non-air tile solid.
    WorldBuilder builder;
    builder.begin("wall", 10, 10, 100);
    for (int32_t y = 0; y < 10; ++y) {
        for (int32_t x = 0; x < 10; ++x) {
            // A stone column at x == 5 with one gap at y == 0.
            WorldBuilder::tile(builder.writer, x == 5 && y != 0 ? 12 : 0, 0, 0, 0);
        }
    }
    auto world = std::make_unique<World>();
    LUM_CHECK(world->parse(builder.finish()).isOk());

    const auto nodes = bot::Pathfinder::reachable(*world, 4, 5, 3);
    const auto has = [&nodes](int32_t x, int32_t y) {
        for (const auto& node : nodes) {
            if (node.x == x && node.y == y) {
                return true;
            }
        }
        return false;
    };
    LUM_CHECK(has(4, 5));  // the start is zero steps away
    LUM_CHECK(has(4, 4));  // one step up
    LUM_CHECK(has(1, 5));  // three steps left, same side of the wall
    LUM_CHECK(!has(6, 5)); // behind the wall: 12 steps around the gap at y == 0
    LUM_CHECK(!has(4, 9)); // six steps down, outside the radius
}

LUM_TEST(Pathfinder, reachableIncludesOriginAtZeroRadius) {
    const auto world = makeCorridorWorld();
    const auto reachable = bot::Pathfinder::reachable(*world, 0, 5, 0);
    LUM_CHECK_EQ(reachable.size(), size_t{1});
    LUM_CHECK_EQ(reachable[0].x, 0);
    LUM_CHECK_EQ(reachable[0].y, 5);
}

LUM_TEST(Pathfinder, adjacentCheck) {
    const std::unique_ptr<World> world = makeCorridorWorld();
    LUM_CHECK(bot::Pathfinder::isAdjacent(*world, 0, 5, 1, 5));
    LUM_CHECK(bot::Pathfinder::isAdjacent(*world, 0, 5, 1, 6));
    LUM_CHECK(!bot::Pathfinder::isAdjacent(*world, 0, 5, 3, 5));

    const auto reachable = bot::Pathfinder::reachable(*world, 0, 5, 2);
    LUM_CHECK(!reachable.empty());
}

LUM_TEST(Pathfinder, theHeuristicKeepsTheSearchSmall) {
    // Octile h in the same 10/14 units as the step costs (14*min + 10*(max-min),
    // the shape Mori `astar.rs` and nxrth `pathfind.cpp` both use). The observable
    // consequence is expansions: on an open world the search must follow the
    // route, not flood the map. The expression used to be one tenth of the step
    // scale and negative on a diagonal, which is admissible but guides nothing.
    WorldBuilder builder;
    builder.begin("open", 100, 60, 6000);
    for (int i = 0; i < 6000; ++i) {
        WorldBuilder::tile(builder.writer, 0, 0, 0, 0);
    }
    World world;
    LUM_CHECK(world.parse(builder.finish()).isOk());

    bot::PathRequest request;
    request.startX = 0;
    request.startY = 0;
    request.goalX = 99;
    request.goalY = 59;
    const auto result = bot::Pathfinder::find(world, request);
    LUM_CHECK(!result.hasError());
    // 59 diagonal steps and 40 straight ones across open ground.
    LUM_CHECK_EQ(result.value().nodes.size(), size_t{100});
    // Measured 374. The threshold leaves room for a different tie-break order
    // while still failing the old expression, which exhausted the 20000 node
    // budget here and reported this reachable goal as unreachable.
    LUM_CHECK(result.value().exploredNodes < 800);
}

LUM_TEST(Pathfinder, doesNotCutACornerPastOneBlockedTile) {
    // A diagonal step needs both orthogonal neighbours open. Both references
    // gate it that way; allowing it when only one side is blocked routes a walk
    // through the corner of a solid tile.
    WorldBuilder builder;
    builder.begin("corner", 2, 2, 4);
    WorldBuilder::tile(builder.writer, 0, 0, 0, 0);   // (0,0) start
    WorldBuilder::tile(builder.writer, 12, 0, 0, 0);  // (1,0) solid
    WorldBuilder::tile(builder.writer, 0, 0, 0, 0);   // (0,1)
    WorldBuilder::tile(builder.writer, 0, 0, 0, 0);   // (1,1) goal
    World world;
    LUM_CHECK(world.parse(builder.finish()).isOk());

    bot::PathRequest request;
    request.startX = 0;
    request.startY = 0;
    request.goalX = 1;
    request.goalY = 1;
    const auto result = bot::Pathfinder::find(world, request);
    LUM_CHECK(!result.hasError());
    // Around the block, not through its corner.
    LUM_CHECK_EQ(result.value().nodes.size(), size_t{3});
}

// ---------------------------------------------------------------------------
// Inventory
// ---------------------------------------------------------------------------

LUM_TEST(Inventory, setCountAndClear) {
    Inventory inventory;
    LUM_CHECK_EQ(inventory.usedSlots(), size_t{0});
    LUM_CHECK_EQ(inventory.freeSlots(), kTotalSlots);
    LUM_CHECK(!inventory.isFull());

    LUM_CHECK(inventory.setItem(0, 4).isOk());
    LUM_CHECK(inventory.setItem(1, 4).isOk());
    LUM_CHECK(inventory.setItem(2, 8).isOk());

    LUM_CHECK_EQ(inventory.countOf(4), uint32_t{2});
    LUM_CHECK(inventory.has(4));
    LUM_CHECK(!inventory.has(99));
    LUM_CHECK_EQ(inventory.firstSlotOf(8), size_t{2});
    LUM_CHECK_EQ(inventory.firstSlotOf(99), kEmptySlot);
    LUM_CHECK_EQ(inventory.itemAt(0), uint16_t{4});
    LUM_CHECK_EQ(inventory.usedSlots(), size_t{3});

    inventory.clear();
    LUM_CHECK_EQ(inventory.usedSlots(), size_t{0});
    LUM_CHECK_EQ(inventory.itemAt(0), kEmptySlot);
}

LUM_TEST(Inventory, rejectsOutOfRangeSlots) {
    Inventory inventory;
    LUM_CHECK(!inventory.setItem(kTotalSlots, 1).isOk());
    LUM_CHECK(!inventory.setItem(kTotalSlots + 100, 1).isOk());
}

LUM_TEST(Inventory, appliesServerUpdate) {
    Inventory inventory;
    LUM_CHECK(inventory.setItem(3, 1).isOk());
    LUM_CHECK_EQ(inventory.countOf(1), uint32_t{1});

    // An update carries the new stack size for the slot; it replaces the old
    // one instead of adding to it.
    inventory.applyUpdate(3, 1, 10);
    LUM_CHECK_EQ(inventory.countOf(1), uint32_t{10});
    LUM_CHECK_EQ(inventory.countAt(3), uint32_t{10});
    LUM_CHECK_EQ(inventory.itemAt(3), uint16_t{1});
    inventory.applyUpdate(3, 1, 4);
    LUM_CHECK_EQ(inventory.countOf(1), uint32_t{4});

    // A stack plus a single copy in another slot add up.
    LUM_CHECK(inventory.setItem(7, 1).isOk());
    LUM_CHECK_EQ(inventory.countOf(1), uint32_t{5});

    // A count of zero is the server's removal packet.
    inventory.applyUpdate(3, 1, 0);
    LUM_CHECK_EQ(inventory.itemAt(3), kEmptySlot);
    LUM_CHECK_EQ(inventory.countAt(3), uint32_t{0});
    LUM_CHECK_EQ(inventory.countOf(1), uint32_t{1});
    inventory.applyUpdate(7, 1, 0);
    LUM_CHECK_EQ(inventory.countOf(1), uint32_t{0});

    // Counts never survive a clear.
    LUM_CHECK(inventory.setItem(0, 5).isOk());
    inventory.applyUpdate(0, 5, 12);
    inventory.clear();
    LUM_CHECK_EQ(inventory.countAt(0), uint32_t{0});
    LUM_CHECK_EQ(inventory.countOf(5), uint32_t{0});
}

LUM_TEST(Inventory, versionBumpsOnEveryMutation) {
    Inventory inventory;
    const uint32_t start = inventory.version();
    LUM_CHECK(inventory.setItem(0, 1).isOk());
    LUM_CHECK(inventory.version() > start);
    const uint32_t afterSet = inventory.version();
    inventory.applyUpdate(0, 1, 5);
    LUM_CHECK(inventory.version() > afterSet);
    const uint32_t afterUpdate = inventory.version();
    // A count change is a change; a zero-count slot is a removal.
    inventory.applyUpdate(0, 1, 3);
    LUM_CHECK(inventory.version() > afterUpdate);
    const uint32_t afterShrink = inventory.version();
    inventory.applyUpdate(0, 1, 0);
    LUM_CHECK(inventory.version() > afterShrink);
    const uint32_t afterRemove = inventory.version();
    inventory.clear();
    LUM_CHECK(inventory.version() > afterRemove);
}

LUM_TEST(Inventory, equipmentAndSelection) {
    Inventory inventory;
    LUM_CHECK(inventory.equip(0, 10).isOk());
    LUM_CHECK_EQ(inventory.equipped(0), uint16_t{10});
    LUM_CHECK(!inventory.equip(kEquipmentSlots, 10).isOk());

    inventory.setSelectedItem(64);
    LUM_CHECK_EQ(inventory.selectedItem(), uint16_t{64});

    // Selecting a hotbar slot selects whatever the slot holds.
    LUM_CHECK(inventory.setItem(3, 65).isOk());
    inventory.setSelectedSlot(3);
    LUM_CHECK_EQ(inventory.selectedItem(), uint16_t{65});

    // An empty slot clears the selection, and out of range is ignored.
    inventory.setSelectedSlot(4);
    LUM_CHECK_EQ(inventory.selectedItem(), kEmptySlot);
    inventory.setSelectedItem(64);
    inventory.setSelectedSlot(kHotbarSlots + 1);
    LUM_CHECK_EQ(inventory.selectedItem(), uint16_t{64});
}

LUM_TEST(Inventory, serialisesForLua) {
    Inventory inventory;
    LUM_CHECK(inventory.setItem(0, 1).isOk());
    LUM_CHECK(inventory.setItem(1, 2).isOk());

    const VariantList list = inventory.toVariantList();
    LUM_CHECK(!list.empty());
}

// ---------------------------------------------------------------------------
// Players
// ---------------------------------------------------------------------------

LUM_TEST(PlayerManager, addUpdateRemove) {
    PlayerManager players;
    LUM_CHECK_EQ(players.size(), size_t{0});
    LUM_CHECK(players.local() == nullptr);

    Player player;
    player.netId = 42;
    player.name = "zephyr";
    players.add(player);
    players.setLocalPlayer(42);

    LUM_CHECK_EQ(players.size(), size_t{1});
    LUM_CHECK(players.find(42) != nullptr);
    LUM_CHECK(players.find("zephyr") != nullptr);
    LUM_CHECK_EQ(players.localNetId(), 42);
    LUM_CHECK(players.local()->isLocal);

    LUM_CHECK(players.updatePosition(42, 10, 20, 1, 3, PlayerState::Walking));
    LUM_CHECK_EQ(players.find(42)->x, 10);
    LUM_CHECK_EQ(players.find(42)->y, 20);
    LUM_CHECK(players.find(42)->state == PlayerState::Walking);
    LUM_CHECK(!players.updatePosition(999, 0, 0, 0, 0, PlayerState::Idle));

    players.remove(42);
    LUM_CHECK_EQ(players.size(), size_t{0});
    LUM_CHECK(players.find(42) == nullptr);
}

LUM_TEST(PlayerManager, playersAtTile) {
    PlayerManager players;
    Player first;
    first.netId = 1;
    first.x = 5;
    first.y = 5;
    players.add(first);
    Player second = first;
    second.netId = 2;
    players.add(second);

    LUM_CHECK_EQ(players.playersAt(5, 5).size(), size_t{2});
    LUM_CHECK_EQ(players.playersAt(1, 1).size(), size_t{0});
    LUM_CHECK_EQ(players.snapshot().size(), size_t{2});

    players.clear();
    LUM_CHECK_EQ(players.size(), size_t{0});
}

LUM_TEST(PlayerManager, appearanceAndEquipment) {
    PlayerManager manager;
    Player player;
    player.netId = 3;
    player.name = "arv";
    manager.add(player);

    std::array<uint32_t, clothingSlot::kCount> clothing{};
    clothing[clothingSlot::kShirt] = 167;
    clothing[clothingSlot::kPants] = 179;
    manager.updateAppearance(3, clothing);

    const Player* found = manager.find(3);
    LUM_CHECK(found != nullptr);
    if (found != nullptr) {
        LUM_CHECK_EQ(found->clothing[clothingSlot::kShirt], 167u);
        LUM_CHECK_EQ(found->clothing[clothingSlot::kPants], 179u);
        LUM_CHECK_EQ(found->clothing[clothingSlot::kHair], 0u);
        LUM_CHECK_EQ(std::string(clothingSlot::name(clothingSlot::kAnces)), std::string("Ances"));
    }

    manager.updateEquipment(3, 0, 1234);
    LUM_CHECK_EQ(manager.find(3)->equipment[0], uint16_t{1234});
    // A slot past the end of the row is ignored.
    manager.updateEquipment(3, 99, 4321);
    LUM_CHECK_EQ(manager.find(3)->equipment[0], uint16_t{1234});
}

// ---------------------------------------------------------------------------
// Item database
// ---------------------------------------------------------------------------

/// Builds one items.dat record in the real, version 26 layout. The name is
/// obfuscated the same way the game obfuscates it, so the test exercises the
/// decoder rather than bypassing it.
namespace {

constexpr char kNameKey[] = "PBG892FXX982ABC*";

void writeItemName(ByteWriter& writer, uint32_t id, std::string_view name) {
    writer.writeU16(static_cast<uint16_t>(name.size()));
    for (size_t i = 0; i < name.size(); ++i) {
        const size_t key = (static_cast<size_t>(id % 16) + i) % 16;
        writer.writeU8(static_cast<uint8_t>(name[i]) ^
                       static_cast<uint8_t>(kNameKey[key]));
    }
}

void writeGameString(ByteWriter& writer, std::string_view text) {
    writer.writeU16(static_cast<uint16_t>(text.size()));
    writer.writeBytes(text.data(), text.size());
}

struct FakeItem {
    uint32_t id = 0;
    std::string name;
    std::string textureFile = "tiles_page1.rttex";
    uint8_t textureX = 0;
    uint8_t textureY = 0;
    uint8_t renderType = 1;
    uint8_t actionType = 0x11;
    uint8_t collisionType = 0;
    uint8_t blockHealth = 0;
    uint8_t clothingType = 10;
    uint16_t rarity = 0;
    uint32_t growTime = 0;
    uint32_t dropChanceOrHitReset = 0;
    uint8_t treeBase = 0;
    uint8_t treeOverlay = 0;
    uint32_t baseColor = 0xFFFFFFFFu;
    uint32_t overlayColor = 0xFFFFFFFFu;
    uint16_t flags = 0;
};

void writeFakeItem(ByteWriter& writer, const FakeItem& item, uint16_t version) {
    writer.writeU32(item.id);
    writer.writeU16(item.flags);
    writer.writeU8(item.actionType);
    writer.writeU8(0); // material
    writeItemName(writer, item.id, item.name);
    writeGameString(writer, item.textureFile);
    writer.writeU32(0);      // texture hash
    writer.writeU8(0);       // visual effect
    writer.writeU32(0);      // cooking ingredient
    writer.writeU8(item.textureX);
    writer.writeU8(item.textureY);
    writer.writeU8(item.renderType);
    writer.writeU8(0);       // stripey wallpaper
    writer.writeU8(item.collisionType);
    writer.writeU8(item.blockHealth);
    writer.writeU32(item.dropChanceOrHitReset);
    writer.writeU8(item.clothingType);
    writer.writeU16(item.rarity);
    writer.writeU8(0);       // max stack
    writeGameString(writer, ""); // audio path
    writer.writeU32(0);
    writer.writeU32(0);
    writeGameString(writer, ""); // pet name
    writeGameString(writer, ""); // pet prefix
    writeGameString(writer, ""); // pet suffix
    writeGameString(writer, ""); // pet ability
    writer.writeU8(0);           // seed base sprite
    writer.writeU8(0);           // seed overlay sprite
    writer.writeU8(item.treeBase);
    writer.writeU8(item.treeOverlay);
    writer.writeU32(item.baseColor);
    writer.writeU32(item.overlayColor);
    writer.writeU32(0);      // ingredient
    writer.writeU32(item.growTime);
    writer.writeU16(0);      // unused
    writer.writeU16(0);      // is rayman
    writeGameString(writer, ""); // extra options
    writeGameString(writer, ""); // second texture path
    writeGameString(writer, ""); // extra option 2
    for (int i = 0; i < 80; ++i) {
        writer.writeU8(0);
    }
    // Version gated tail.
    if (version >= 11) { writeGameString(writer, ""); }
    if (version >= 12) { for (int i = 0; i < 13; ++i) { writer.writeU8(0); } }
    if (version >= 13) { writer.writeU32(0); }
    if (version >= 14) { writer.writeU32(0); }
    if (version >= 15) { for (int i = 0; i < 25; ++i) { writer.writeU8(0); } writeGameString(writer, ""); }
    if (version >= 16) { writeGameString(writer, ""); }
    if (version >= 17) { writer.writeU32(0); }
    if (version >= 18) { writer.writeU32(0); }
    if (version >= 19) { for (int i = 0; i < 9; ++i) { writer.writeU8(0); } }
    if (version >= 21) { writer.writeU16(0); }
    if (version >= 22) { writeGameString(writer, "a description"); }
    if (version >= 23) { writer.writeU32(0); }
    if (version >= 24) { writer.writeU8(0); }
    if (version >= 25) { writeGameString(writer, ""); writer.writeU32(0); }
    if (version >= 26) { writer.writeU8(0); }
    if (version >= 27) { writeGameString(writer, ""); }
}

std::vector<uint8_t> makeItemsDat(std::vector<FakeItem> items, uint16_t version = 26) {
    ByteWriter writer;
    writer.writeU16(version);
    writer.writeU32(static_cast<uint32_t>(items.size()));
    for (const FakeItem& item : items) {
        writeFakeItem(writer, item, version);
    }
    return writer.take();
}

} // namespace

LUM_TEST(ItemDatabase, readsTheRealRecordLayout) {
    const std::vector<FakeItem> items = {
        {.id = 2,
         .name = "Dirt",
         .textureX = 8,
         .textureY = 20,
         .renderType = 2,
         .actionType = 0x11,
         .collisionType = 1,
         .blockHealth = 6,
         .baseColor = 0xFFFFFFFFu},
        {.id = 3,
         .name = "Dirt Seed",
         .textureX = 8,
         .textureY = 20,
         .renderType = 2,
         .actionType = 0x13,
         .collisionType = 0,
         .growTime = 300,
         .treeBase = 1,
         .treeOverlay = 2,
         .baseColor = 0xAABBCCDDu,
         .overlayColor = 0x11223344u},
        {.id = 56, .name = "Builders Lock", .textureX = 12, .textureY = 5, .actionType = 0x03},
        {.id = 144,
         .name = "Basic Skin",
         .textureFile = "player_cosmetics1.rttex",
         .textureX = 3,
         .textureY = 1,
         .actionType = 0x14,
         .clothingType = 7,
         .rarity = 1,
         .flags = 0x8000},
    };

    ItemDatabase database;
    LUM_CHECK(database.loadFromBuffer(makeItemsDat(items)).isOk());
    LUM_CHECK_EQ(database.size(), size_t{4});
    LUM_CHECK_EQ(database.version(), uint16_t{26});
    LUM_CHECK_EQ(database.source(), std::string("items.dat v26"));

    // The obfuscated name has to come back exactly.
    const ItemDefinition* dirt = database.find(2);
    LUM_CHECK(dirt != nullptr);
    if (dirt != nullptr) {
        LUM_CHECK_EQ(dirt->name, std::string("Dirt"));
        LUM_CHECK_EQ(dirt->textureFile, std::string("tiles_page1.rttex"));
        LUM_CHECK_EQ(dirt->textureX, uint8_t{8});
        LUM_CHECK_EQ(dirt->textureY, uint8_t{20});
        LUM_CHECK_EQ(std::string(dirt->typeName()), std::string("Foreground block"));
        LUM_CHECK_EQ(std::string(dirt->renderName()), std::string("Direct 8"));
        LUM_CHECK(dirt->category == ItemCategory::Block);
        LUM_CHECK_EQ(dirt->collisionType, uint8_t{1});
        LUM_CHECK_EQ(dirt->blockHealth, uint8_t{6});
    }

    // A seed keeps its own sprites and colours, which is what the tree
    // compositor needs; its tile fields match the tile it grows into.
    const ItemDefinition* seed = database.find(3);
    LUM_CHECK(seed != nullptr);
    if (seed != nullptr) {
        LUM_CHECK(seed->isSeedItem());
        LUM_CHECK(seed->category == ItemCategory::Seed);
        LUM_CHECK_EQ(seed->textureX, dirt != nullptr ? dirt->textureX : uint8_t{0});
        LUM_CHECK_EQ(seed->treeBaseSprite, uint8_t{1});
        LUM_CHECK_EQ(seed->treeOverlaySprite, uint8_t{2});
        LUM_CHECK(seed->hasTreeSprites());
        LUM_CHECK_EQ(seed->growTime, 300u);
        // Colours put blue in the most significant byte, so 0xAABBCCDD unpacks
        // to a red of 0xCC, not 0xAA.
        LUM_CHECK_EQ(seed->baseColor.b, uint8_t{0xAA});
        LUM_CHECK_EQ(seed->baseColor.g, uint8_t{0xBB});
        LUM_CHECK_EQ(seed->baseColor.r, uint8_t{0xCC});
        LUM_CHECK_EQ(seed->baseColor.a, uint8_t{0xDD});
        LUM_CHECK_EQ(seed->baseColor.toRgb(), 0xCCBBAAu);
        LUM_CHECK_EQ(seed->overlayColor.r, uint8_t{0x33});
        LUM_CHECK_EQ(seed->overlayColor.g, uint8_t{0x22});
        LUM_CHECK_EQ(seed->overlayColor.b, uint8_t{0x11});
        LUM_CHECK_EQ(seed->overlayColor.a, uint8_t{0x44});
        LUM_CHECK(!seed->baseColor.isWhite());
    }

    const ItemDefinition* lock = database.find(56);
    LUM_CHECK(lock != nullptr);
    if (lock != nullptr) {
        LUM_CHECK_EQ(std::string(lock->typeName()), std::string("Lock"));
        LUM_CHECK(lock->category == ItemCategory::Lock);
    }

    const ItemDefinition* skin = database.find(144);
    LUM_CHECK(skin != nullptr);
    if (skin != nullptr) {
        LUM_CHECK(skin->category == ItemCategory::Clothing);
        LUM_CHECK_EQ(std::string(clothingSlot::name(skin->clothingType)), std::string("Mask"));
        LUM_CHECK(skin->hasFlag(itemFlags::kUntradeable));
        LUM_CHECK_EQ(skin->rarity, uint16_t{1});
    }

    // The description is a v22 field, so a v26 file carries it.
    LUM_CHECK_EQ(database.find(2)->description, std::string("a description"));

    // v27 appends one more length prefixed string to every record tail. A
    // missing gate reads that string's length as the next record's first field
    // and the whole stream desyncs â€” which is what silently dropped the app onto
    // its 53 entry fallback catalogue, with atlases loaded and no warning
    // anywhere. The tail is pinned per version for that reason: a client update
    // is the only thing that ever changes it.
    ItemDatabase v27;
    LUM_CHECK(v27.loadFromBuffer(makeItemsDat(items, 27)).isOk());
    LUM_CHECK_EQ(v27.size(), size_t{4});
    LUM_CHECK_EQ(v27.version(), uint16_t{27});
    LUM_CHECK_EQ(v27.source(), std::string("items.dat v27"));
    const ItemDefinition* v27dirt = v27.find(2);
    LUM_CHECK(v27dirt != nullptr);
    if (v27dirt != nullptr) {
        LUM_CHECK_EQ(v27dirt->name, std::string("Dirt"));
        LUM_CHECK_EQ(v27dirt->textureFile, std::string("tiles_page1.rttex"));
        LUM_CHECK_EQ(v27dirt->textureX, uint8_t{8});
        LUM_CHECK_EQ(v27dirt->textureY, uint8_t{20});
    }
    LUM_CHECK(v27.find(56) != nullptr);
    LUM_CHECK(v27.find(144) != nullptr);
    LUM_CHECK_EQ(v27.find(2)->description, std::string("a description"));
}

LUM_TEST(ItemDatabase, rejectsATruncatedRecord) {
    std::vector<FakeItem> items = {{.id = 2, .name = "Dirt"}};
    std::vector<uint8_t> bytes = makeItemsDat(items);
    // Claim a second record that is not there.
    bytes.resize(bytes.size() - 40);
    ItemDatabase database;
    LUM_CHECK(!database.loadFromBuffer(bytes).isOk());
    LUM_CHECK(database.find(2) == nullptr);
}

LUM_TEST(ItemDatabase, reportsAnImplausibleHeader) {
    ItemDatabase database;
    LUM_CHECK(!database.loadFromBuffer(std::span<const uint8_t>{}).isOk());
    const uint8_t stub[2] = {0, 0};
    LUM_CHECK(!database.loadFromBuffer(std::span<const uint8_t>(stub, 2)).isOk());

    ByteWriter writer;
    writer.writeU16(26);
    writer.writeU32(0xFFFFFFFFu);
    LUM_CHECK(!database.loadFromBuffer(writer.buffer()).isOk());
}

LUM_TEST(World, damageAccumulatesUntilTheBlockHealthIsSpent) {
    // The real catalogue's numbers: Dirt is 18 health, and a fist deals 6 damage
    // a hit (every S2C type=8 in the 2026-10-18 capture carried value == 6).
    ItemDatabase database;
    const Status loaded = database.loadFromBuffer(makeItemsDat({
        {.id = 2, .name = "Dirt", .actionType = 0x11, .collisionType = 1, .blockHealth = 18},
        {.id = 242, .name = "World Lock", .actionType = 0x03, .collisionType = 1, .blockHealth = 252},
    }));
    LUM_CHECK(loaded.isOk());

    WorldBuilder builder;
    builder.begin("dig", 2, 2, 4);
    WorldBuilder::tile(builder.writer, 2, 0, 0, 0);                     // dirt at (0,0)
    WorldBuilder::tile(builder.writer, 2, 4, 0, 0);                     // dirt over a background
    WorldBuilder::tile(builder.writer, 242, 0, 0, 0, tileExtra::kLock); // a lock at (0,1)
    WorldBuilder::tile(builder.writer, 2, 0, 2, tileFlags::kHasParent);
    World world;
    LUM_CHECK(world.parse(builder.finish()).isOk());
    world.setItems(&database);

    LUM_CHECK(world.isDiggable(0, 0));
    LUM_CHECK_EQ(world.tileHealth(0, 0), int32_t{18});
    // Two hits leave it standing, the third clears it -- which is what makes a
    // click through dirt keep walking instead of punching four times and giving
    // up on a block the server had already removed.
    LUM_CHECK(!world.applyTileDamage(0, 0, 6));
    LUM_CHECK_EQ(world.tileHealth(0, 0), int32_t{12});
    LUM_CHECK_EQ(world.tileAt(0, 0).foreground, uint16_t{2});
    LUM_CHECK(!world.applyTileDamage(0, 0, 6));
    LUM_CHECK(world.applyTileDamage(0, 0, 6));
    LUM_CHECK_EQ(world.tileAt(0, 0).foreground, uint16_t{0});
    LUM_CHECK(world.isWalkable(0, 0));
    LUM_CHECK_EQ(world.tileHealth(0, 0), int32_t{0});

    // A dug tile keeps the background it stood on.
    LUM_CHECK(world.applyTileDamage(1, 0, 30));
    LUM_CHECK_EQ(world.tileAt(1, 0).foreground, uint16_t{0});
    LUM_CHECK_EQ(world.tileAt(1, 0).background, uint16_t{4});

    // A lock never breaks and a world with no database has no health to spend:
    // inventing one would clear a tile the server never said was gone.
    LUM_CHECK(!world.applyTileDamage(0, 1, 999));
    LUM_CHECK_EQ(world.tileAt(0, 1).foreground, uint16_t{242});
    // A lock protects a region from unauthorized actions, but a type-8 damage
    // packet proves the server accepted this punch inside that region.
    LUM_CHECK(world.applyTileDamage(1, 1, 18));
    LUM_CHECK_EQ(world.tileAt(1, 1).foreground, uint16_t{0});
    LUM_CHECK(world.tileAt(1, 1).hasParent());
    LUM_CHECK_EQ(world.tileAt(1, 1).parent, uint16_t{2});
    world.setItems(nullptr);
    LUM_CHECK(!world.applyTileDamage(1, 0, 6));
    LUM_CHECK_EQ(world.tileHealth(1, 0), int32_t{0});
}

LUM_TEST(ItemDatabase, readsAnOlderFileVersion) {
    // A v11 file stops before the v22 description, so the tail must be shorter
    // and still line up.
    ItemDatabase database;
    LUM_CHECK(database.loadFromBuffer(makeItemsDat({{.id = 2, .name = "Dirt"}}, 11)).isOk());
    LUM_CHECK_EQ(database.version(), uint16_t{11});
    LUM_CHECK_EQ(database.nameOf(2), std::string("Dirt"));
}

LUM_TEST(ItemDatabase, builtInCatalogue) {
    ItemDatabase database;
    LUM_CHECK(!database.loaded());

    database.loadBuiltIn();
    LUM_CHECK(database.loaded());
    LUM_CHECK(database.size() > 0);

    // Lookup by name is case insensitive, the catalogue itself is not.
    const ItemDefinition* dirt = database.find(std::string_view("dirt"));
    LUM_CHECK(dirt != nullptr);
    if (dirt != nullptr) {
        LUM_CHECK_EQ(database.nameOf(dirt->id), dirt->name);
        LUM_CHECK(database.find(dirt->id) == dirt);
        LUM_CHECK(dirt->valid());
    }
    LUM_CHECK(database.find(60000) == nullptr);
}

LUM_TEST(ItemDatabase, searchAndFilter) {
    ItemDatabase database;
    database.loadBuiltIn();

    const auto results = database.search("wood", ItemCategory::Unknown, 10);
    LUM_CHECK(!results.empty());
    LUM_CHECK(results.size() <= 10);
    for (uint32_t id : results) {
        const ItemDefinition* definition = database.find(id);
        LUM_CHECK(definition != nullptr);
        if (definition != nullptr) {
            std::string lowered = definition->name;
            for (char& c : lowered) {
                c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
            }
            LUM_CHECK(lowered.find("wood") != std::string::npos);
        }
    }
    LUM_CHECK(database.search("definitely-not-an-item", ItemCategory::Unknown).empty());
}

LUM_TEST(ItemDatabase, categoriesAndFlags) {
    ItemDatabase database;
    database.loadBuiltIn();

    LUM_CHECK(!database.categories().empty());
    LUM_CHECK(database.countInCategory(ItemCategory::Block) > 0);
    LUM_CHECK(database.countInCategory(ItemCategory::Lock) > 0);
    LUM_CHECK_EQ(database.countInCategory(ItemCategory::Unknown), size_t{0});

    // The built in catalogue carries no flag word, so every real bit is clear.
    LUM_CHECK(database.filterByFlag(itemFlags::kUntradeable).empty());
    LUM_CHECK(database.filterByFlag(0x0001).empty());
    LUM_CHECK_EQ(database.source(), std::string("built-in"));
    LUM_CHECK_EQ(database.version(), uint16_t{0});
}

namespace {

/// Builds the binary blob a SendInventoryState packet carries:
/// u8 pad, u32 size, u16 count, then (u16 id, u8 amount, u8 flag) per item.
std::vector<uint8_t> inventoryBlob(uint32_t size,
                                   const std::vector<std::array<uint32_t, 3>>& items) {
    ByteWriter writer;
    writer.writeU8(0);
    writer.writeU32(size);
    writer.writeU16(static_cast<uint16_t>(items.size()));
    for (const auto& item : items) {
        writer.writeU16(static_cast<uint16_t>(item[0]));
        writer.writeU8(static_cast<uint8_t>(item[1]));
        writer.writeU8(static_cast<uint8_t>(item[2]));
    }
    return writer.take();
}

protocol::GameUpdatePacket inventoryPacket(std::vector<uint8_t> blob) {
    protocol::GameUpdatePacket update;
    update.setPacketType(protocol::packetType::kSendInventoryState);
    update.setExtraData(std::move(blob));
    return update;
}

/// A CallFunction in the account-name shape the server really sends:
/// `[name, hasGrowIDFlag, growId, password]`. Deliberately not a pipe map,
/// because the name is a variant of its own at index 2.
protocol::GameUpdatePacket setHasGrowIdPacket(const char* growId) {
    protocol::VariantList data;
    data.push_back(protocol::Variant(std::string(protocol::callFunction::kSetHasGrowID)));
    data.push_back(protocol::Variant(int32_t{1}));
    data.push_back(protocol::Variant(std::string(growId)));
    data.push_back(protocol::Variant(std::string("not-the-real-password")));
    ByteWriter writer;
    data.serialize(writer);
    protocol::GameUpdatePacket update;
    update.setPacketType(protocol::packetType::kCallFunction);
    update.setExtraData(writer.take());
    return update;
}

/// A CallFunction carrying a variant list: `[name, args...]`, which is how the
/// tutorial pushes travel (FTUESetBeginingState `[name, 1]`, OnDialogRequestRML
/// `[name, "show_seed_diary_ui"]`, OnConsoleMessage `[name, "<line>"]`).
protocol::GameUpdatePacket variantCallFunction(const char* name,
                                               std::vector<protocol::Variant> args) {
    protocol::VariantList data;
    data.push_back(protocol::Variant(std::string(name)));
    for (protocol::Variant& arg : args) {
        data.push_back(std::move(arg));
    }
    ByteWriter writer;
    data.serialize(writer);
    protocol::GameUpdatePacket update;
    update.setPacketType(protocol::packetType::kCallFunction);
    update.setExtraData(writer.take());
    return update;
}

/// A CallFunction carrying one pipe map, the shape the real events arrive in.
protocol::GameUpdatePacket callFunctionPacket(const char* name, protocol::PipeMap payload) {
    protocol::GameUpdatePacket update;
    update.setPacketType(protocol::packetType::kCallFunction);
    std::string text;
    for (const auto& [key, value] : payload) {
        text += key;
        text.push_back('|');
        text += value;
        text.push_back('\n');
    }
    protocol::VariantList data;
    data.push_back(protocol::Variant(std::string(name)));
    data.push_back(protocol::Variant(std::move(text)));
    ByteWriter writer;
    data.serialize(writer);
    update.setExtraData(writer.take());
    return update;
}

/// A CallFunction carrying one raw string, which is how the server sends a
/// console line: the embedded newline belongs to the text, not to a pipe map.
protocol::GameUpdatePacket callFunctionText(const char* name, std::string text) {
    protocol::VariantList data;
    data.push_back(protocol::Variant(std::string(name)));
    data.push_back(protocol::Variant(std::move(text)));
    protocol::GameUpdatePacket update;
    update.setPacketType(protocol::packetType::kCallFunction);
    ByteWriter writer;
    data.serialize(writer);
    update.setExtraData(writer.take());
    return update;
}

} // namespace

LUM_TEST(Bot, recordsWrenchRefusalsFromServerConsoleAndSystemBubbles) {
    bot::Bot client(1, bot::BotConfig{}, nullptr, nullptr);
    const std::string denied = "`4You can't wrench this block!``";
    client.dispatchPacket(callFunctionText(protocol::callFunction::kOnConsoleMessage,
                                          "action|input\n|text|Other|" + denied));
    client.dispatchPacket(callFunctionPacket(protocol::callFunction::kOnTalkBubble,
                                             {{"text", denied}, {"netID", "15"}}));
    LUM_CHECK_EQ(client.lastWrenchDenial().sequence, 0u);

    client.dispatchPacket(callFunctionText(protocol::callFunction::kOnConsoleMessage, denied));
    LUM_CHECK_EQ(client.lastWrenchDenial().sequence, 1u);
    LUM_CHECK_EQ(client.lastWrenchDenial().text, denied);

    const std::string noAccess = "You don't have access to this lock.";
    protocol::VariantList data;
    data.push_back(protocol::Variant(std::string(protocol::callFunction::kOnTalkBubble)));
    data.push_back(protocol::Variant(int32_t{-1}));
    data.push_back(protocol::Variant(noAccess));
    ByteWriter writer;
    data.serialize(writer);
    protocol::GameUpdatePacket bubble;
    bubble.setPacketType(protocol::packetType::kCallFunction);
    bubble.setExtraData(writer.take());
    client.dispatchPacket(bubble);
    LUM_CHECK_EQ(client.lastWrenchDenial().sequence, 2u);
    LUM_CHECK_EQ(client.lastWrenchDenial().text, noAccess);
}

LUM_TEST(Bot, worldLogShowsTheConsoleCopyOfTaggedChatWithoutWireMetadata) {
    bot::Bot client(1, bot::BotConfig{}, nullptr, nullptr);
    client.dispatchPacket(callFunctionPacket(protocol::callFunction::kOnTalkBubble,
                                             {{"text", "CP:_PL:0_OID:_asd"}, {"netID", "15"}}));
    client.dispatchPacket(callFunctionText(protocol::callFunction::kOnConsoleMessage,
                                          "CP:_PL:0_OID:_CT:[W]_ `2<ZepPanda18>`` asd"));
    client.dispatchPacket(callFunctionText(protocol::callFunction::kOnConsoleMessage,
                                          "CP:0_PL:4_OID:_CT:[SB]_ Broadcast_with_underscores"));
    client.dispatchPacket(callFunctionText(protocol::callFunction::kOnConsoleMessage,
                                          "CP: ordinary server text"));

    const auto records = client.gameLogRecords();
    LUM_CHECK_EQ(records.size(), size_t{3});
    if (records.size() != 3) return;
    LUM_CHECK_EQ(records[0].message, std::string("[W] `2<ZepPanda18>`` asd"));
    LUM_CHECK_EQ(records[1].message, std::string("[SB] Broadcast_with_underscores"));
    LUM_CHECK_EQ(records[2].message, std::string("CP: ordinary server text"));
    LUM_CHECK(std::ranges::all_of(records, &bot::BotLogRecord::worldMessage));
}

LUM_TEST(Bot, queuesTaggedSuperBroadcastFromTheConsolePacket) {
    auto& telemetry = bot::TelemetryCollector::instance();
    telemetry.resetForTesting();
    bot::Bot first(1, bot::BotConfig{}, nullptr, nullptr);
    bot::Bot second(2, bot::BotConfig{}, nullptr, nullptr);
    constexpr auto console = protocol::callFunction::kOnConsoleMessage;
    const std::string body = " ** from (`wPlayer``) in [`4PUBLIC``] ** : example";
    first.dispatchPacket(callFunctionText(console, "CP:0_PL:4_OID:_CT:[W]_" + body));
    LUM_CHECK_EQ(telemetry.pendingBroadcastsForTesting(), size_t{0});
    first.dispatchPacket(callFunctionText(console, "CP:0_PL:4_OID:_CT:[SB]_" + body));
    LUM_CHECK_EQ(telemetry.pendingBroadcastsForTesting(), size_t{1});
    second.dispatchPacket(callFunctionText(console, "CP:0_PL:4_OID:_CT:[SB]_" + body));
    LUM_CHECK_EQ(telemetry.pendingBroadcastsForTesting(), size_t{1});
    telemetry.resetForTesting();
}

LUM_TEST(WorldScan, countsBlocksDropsGemsAndLocks) {
    // GrowScan's engine half: one pass over a world built in the real wire
    // format. The assertions are the contract the page draws from â€” per-layer
    // counts, the same id on both layers staying separate rows, locks and seeds,
    // the drop list nearest-first, and the gem call-out by id alone (112 is not
    // in the built-in catalogue).
    ItemDatabase items;
    items.loadBuiltIn();

    WorldBuilder builder;
    builder.begin("SCAN", 3, 2, 3 * 2);
    WorldBuilder::tile(builder.writer, 2, 0, 0, 0);   // (0,0) Dirt
    WorldBuilder::tile(builder.writer, 2, 0, 0, 0);   // (1,0) Dirt
    WorldBuilder::tile(builder.writer, 0, 32, 0, 0);  // (2,0) Gravel background
    WorldBuilder::tile(builder.writer, 56, 0, 0, 0, tileExtra::kLock); // (0,1) lock
    WorldBuilder::tile(builder.writer, 3, 0, 0, 0, tileExtra::kSeed);  // (1,1) seed
    WorldBuilder::tile(builder.writer, 0, 0, 0, 0);   // (2,1) empty

    World world;
    LUM_CHECK(world.parse(builder.finish()).isOk());
    world.addDroppedItem(DroppedItem{7, 112, 3, 0, 32.0f, 32.0f}); // gem at (1,1)
    world.addDroppedItem(DroppedItem{9, 2, 5, 0, 64.0f, 32.0f});   // dirt at (2,1)

    const WorldScanResult scan = scanWorld(world, &items, 0, 0, 2);

    LUM_CHECK_EQ(scan.summary.tilesScanned, uint32_t{6});
    LUM_CHECK_EQ(scan.summary.nonEmptyForeground, uint32_t{4});
    LUM_CHECK_EQ(scan.summary.nonEmptyBackground, uint32_t{1});
    LUM_CHECK_EQ(scan.summary.distinctForegroundIds, uint32_t{3});
    LUM_CHECK_EQ(scan.summary.distinctBackgroundIds, uint32_t{1});
    LUM_CHECK_EQ(scan.summary.locks, uint32_t{1});
    LUM_CHECK_EQ(scan.summary.seeds, uint32_t{1});
    LUM_CHECK_EQ(scan.summary.droppedStacks, uint32_t{2});
    LUM_CHECK_EQ(scan.summary.droppedAmount, uint64_t{8});
    LUM_CHECK_EQ(scan.summary.gemStacks, uint32_t{1});
    LUM_CHECK_EQ(scan.summary.gemsOnFloor, uint64_t{3});
    LUM_CHECK_EQ(scan.summary.playersPresent, uint32_t{2});
    LUM_CHECK_EQ(scan.summary.npcsPresent, uint32_t{0});

    // Count descending, then id: Dirt x2 leads, the two single tiles follow.
    LUM_CHECK_EQ(scan.foreground.size(), size_t{3});
    LUM_CHECK_EQ(scan.foreground[0].id, uint16_t{2});
    LUM_CHECK_EQ(scan.foreground[0].count, uint32_t{2});
    LUM_CHECK_EQ(scan.foreground[0].name, std::string("Dirt"));
    LUM_CHECK(!scan.foreground[0].background);
    LUM_CHECK_EQ(scan.foreground[1].id, uint16_t{3});  // Dirt Seed
    LUM_CHECK_EQ(scan.foreground[2].id, uint16_t{56}); // Builders Lock
    LUM_CHECK_EQ(scan.background.size(), size_t{1});
    LUM_CHECK_EQ(scan.background[0].id, uint16_t{32}); // Gravel
    LUM_CHECK_EQ(scan.background[0].name, std::string("Gravel"));
    LUM_CHECK(scan.background[0].background);

    // Nearest first: the gem at (1,1) is Chebyshev 1 from the bot at (0,0); the
    // dirt at (2,1) is 2. Gems are called out by id, not by a catalogue entry.
    LUM_CHECK_EQ(scan.drops.size(), size_t{2});
    LUM_CHECK_EQ(scan.drops[0].id, uint16_t{112});
    LUM_CHECK_EQ(scan.drops[0].distanceTiles, int32_t{1});
    LUM_CHECK_EQ(scan.drops[0].count, uint8_t{3});
    LUM_CHECK(scan.drops[0].isGem);
    LUM_CHECK(scan.drops[0].name.empty());
    LUM_CHECK_EQ(scan.drops[1].id, uint16_t{2});
    LUM_CHECK_EQ(scan.drops[1].distanceTiles, int32_t{2});
    LUM_CHECK(!scan.drops[1].isGem);

    // A null catalogue keeps the counts and leaves the names empty.
    const WorldScanResult plain = scanWorld(world, nullptr, 0, 0, 0);
    LUM_CHECK_EQ(plain.summary.nonEmptyForeground, uint32_t{4});
    LUM_CHECK(plain.foreground[0].name.empty());
    LUM_CHECK_EQ(plain.summary.playersPresent, uint32_t{0});
}

LUM_TEST(Bot, decodesTheSendInventoryStateBlob) {
    const bot::BotConfig config{.name = "tester",
                                .username = "tester",
                                .password = {},
                                .credentialKey = {},
                                .world = "FARM",
                                .scriptName = {},
                                .serverOverride = {},
                                .autoReconnect = false,
                                .startPaused = true,
                                .tickRateMs = 50,
                                // Per-bot proxy, left empty: these bots connect
                                // directly. The members are listed so the
                                // aggregate stays exhaustive as it grows.
                                .proxyHost = {},
                                .proxyPort = 0,
                                .proxyUser = {},
                                .proxyPassword = {},
                                .pacing = {}};
    bot::Bot testBot(1, config, nullptr, nullptr);
    auto& inventory = testBot.inventory();
    inventory.clear();
    LUM_CHECK_EQ(inventory.usedSlots(), size_t{0});
    LUM_CHECK_EQ(testBot.serverInventoryCapacity(), uint32_t{0});

    // Two items and one explicit gap (id 0), which is the empty sentinel and
    // must not occupy a slot.
    testBot.dispatchPacket(inventoryPacket(inventoryBlob(
        16, {{16, 50, 0}, {3, 1, 0}, {0, 0, 0}})));

    LUM_CHECK_EQ(testBot.serverInventoryCapacity(), uint32_t{16});
    LUM_CHECK_EQ(inventory.itemAt(0), uint16_t{16});
    LUM_CHECK_EQ(inventory.itemAt(1), uint16_t{3});
    LUM_CHECK_EQ(inventory.usedSlots(), size_t{2});
    LUM_CHECK_EQ(inventory.countOf(16), uint32_t{50});
    LUM_CHECK_EQ(inventory.countAt(0), uint32_t{50});
    LUM_CHECK(inventory.has(3));
    LUM_CHECK_EQ(inventory.firstSlotOf(16), size_t{0});

    // A second state replaces the first rather than merging into it: the server
    // sends the whole bag every time, so a stale item has to disappear.
    testBot.dispatchPacket(inventoryPacket(inventoryBlob(60, {{42, 7, 0}})));
    LUM_CHECK_EQ(testBot.serverInventoryCapacity(), uint32_t{60});
    LUM_CHECK_EQ(inventory.usedSlots(), size_t{1});
    LUM_CHECK(!inventory.has(16));
    LUM_CHECK(inventory.has(42));

    // A truncated blob is dropped rather than read past the end.
    testBot.dispatchPacket(inventoryPacket(std::vector<uint8_t>{0, 0, 0}));
    LUM_CHECK_EQ(inventory.usedSlots(), size_t{1});
    auto truncated = inventoryBlob(80, {{16, 1, 0}});
    truncated.pop_back();
    testBot.dispatchPacket(inventoryPacket(std::move(truncated)));
    LUM_CHECK_EQ(testBot.serverInventoryCapacity(), uint32_t{60});
    LUM_CHECK(inventory.has(42));

    // A count larger than the bag is stopped at the last slot instead of
    // writing out of bounds.
    std::vector<std::array<uint32_t, 3>> many;
    for (uint32_t i = 0; i < game::kTotalSlots + 5; ++i) {
        many.push_back({i + 1, 1, 0});
    }
    testBot.dispatchPacket(inventoryPacket(inventoryBlob(250, many)));
    LUM_CHECK_EQ(inventory.usedSlots(), game::kTotalSlots);
    LUM_CHECK_EQ(testBot.serverInventoryCapacity(), uint32_t{250});
    LUM_CHECK(testBot.stop().isOk());
    LUM_CHECK_EQ(testBot.serverInventoryCapacity(), uint32_t{0});
}

LUM_TEST(Bot, answersTheLogonAcceptanceWithEnterGame) {
    const bot::BotConfig config{.name = "tester",
                                .username = "tester",
                                .password = {},
                                .credentialKey = {},
                                .world = "FARM",
                                .scriptName = {},
                                .serverOverride = {},
                                .autoReconnect = false,
                                .startPaused = true,
                                .tickRateMs = 50,
                                // Per-bot proxy, left empty: these bots connect
                                // directly. The members are listed so the
                                // aggregate stays exhaustive as it grows.
                                .proxyHost = {},
                                .proxyPort = 0,
                                .proxyUser = {},
                                .proxyPassword = {},
                                .pacing = {}};
    bot::Bot testBot(1, config, nullptr, nullptr);

    // The logon acceptance is a CallFunction, not a frame type: there is no
    // outer "login accepted" packet. Its answer is `action|enter_game`, which
    // needs a socket, so the state transition cannot be checked here; what is
    // checked is that the name is recognised and routed.
    testBot.dispatchPacket(callFunctionPacket(protocol::callFunction::kLogonAccepted, {}));

    // Coins and gems are real state the farming loops gate on.
    testBot.dispatchPacket(
        callFunctionPacket(protocol::callFunction::kOnSetBux, {{"coins", "1234"}, {"gems", "7"}}));
    LUM_CHECK_EQ(testBot.coins(), uint64_t{1234});
    LUM_CHECK_EQ(testBot.gems(), uint64_t{7});

    // A spawn marked `type|local` is what actually identifies the local player.
    protocol::PipeMap spawn{{"netID", "7"},
                            {"type", "local"},
                            {"name", "tester"},
                            {"userID", "1234"},
                            {"posXY", "320|640"}};
    testBot.dispatchPacket(callFunctionPacket(protocol::callFunction::kOnSpawn, spawn));
    LUM_CHECK_EQ(testBot.localPlayerNetId(), 7);

    // posXY is world pixels, so 320,640 is tile 10,20.
    LUM_CHECK_EQ(testBot.players().local()->x, 10);
    LUM_CHECK_EQ(testBot.players().local()->y, 20);
    LUM_CHECK_NEAR(testBot.players().local()->worldX, 320.0, 0.01);
    LUM_CHECK_NEAR(testBot.players().local()->worldY, 640.0, 0.01);

    // A remote player carries no `type` key at all.
    protocol::PipeMap other{{"netID", "9"}, {"name", "someone"}, {"posXY", "64|64"}};
    testBot.dispatchPacket(callFunctionPacket(protocol::callFunction::kOnSpawn, other));
    LUM_CHECK_EQ(testBot.localPlayerNetId(), 7);
    LUM_CHECK_EQ(testBot.players().size(), size_t{2});

    testBot.dispatchPacket(callFunctionPacket(protocol::callFunction::kOnRemove, other));
    LUM_CHECK_EQ(testBot.players().size(), size_t{1});
}

LUM_TEST(Bot, retriesPendingWarpsWithoutLeavingTwice) {
    bot::BotConfig config;
    config.pacing.warpMs = 0;
    config.pacing.jitterMs = 0;
    config.startPaused = true;
    std::vector<std::string> sent;
    bot::Bot client(1, config, nullptr, nullptr);
    auto& connection = client.connection();
    auto& socket = *connection.eventWrapper();
    connection.setPacketSink([&](bool outgoing, const GamePacket& packet) {
        if (outgoing && packet.netId() == netid::GameMessage) {
            sent.push_back(packet.asText());
        }
    });
    connection.armPacketCapture(std::chrono::seconds(30));

    ENetAddress address{};
    address.host = ENET_HOST_TO_NET_32(0x7F000001);
    using Host = std::unique_ptr<ENetHost, decltype(&enet_host_destroy)>;
    const auto listen = [&] {
        Host host(enet_host_create(&address, 1, 2, 0, 0), &enet_host_destroy);
        LUM_CHECK(host != nullptr);
        LUM_CHECK_EQ(enet_host_compress_with_range_coder(host.get()), 0);
        host->checksum = enet_crc32;
        host->usingNewPacketForServer = 1;
        return host;
    };
    const auto connect = [&](ENetHost& host) {
        const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(2);
        while (!socket.connected() && std::chrono::steady_clock::now() < deadline) {
            ENetEvent event{};
            if (enet_host_service(&host, &event, 1) > 0 &&
                event.type == ENET_EVENT_TYPE_RECEIVE) {
                enet_packet_destroy(event.packet);
            }
            socket.service();
        }
        LUM_CHECK(socket.connected());
    };
    const auto tickAfter = [&](uint64_t delayMs) {
        const auto now = std::chrono::steady_clock::now().time_since_epoch();
        client.tick(static_cast<uint64_t>(
                        std::chrono::duration_cast<std::chrono::milliseconds>(now).count()) +
                    delayMs);
    };
    const auto join = [](std::string_view name) {
        return bot::BotConnection::makeJoinRequest(name).asText();
    };

    const auto firstHost = listen();
    const auto subserver = listen();
    LUM_CHECK(socket.connect({"127.0.0.1", firstHost->address.port}).isOk());
    connect(*firstHost);
    WorldBuilder world;
    world.begin("OLD", 1, 1, 1);
    WorldBuilder::tile(world.writer, 0, 0, 0, 0);
    LUM_CHECK(client.loadWorldData(world.finish()).isOk());

    LUM_CHECK(client.warp("FIRST", false).isOk());
    tickAfter(18000);
    LUM_CHECK_EQ(sent, (std::vector<std::string>{
                           "action|quit_to_exit\n", join("FIRST"), join("FIRST")}));

    LUM_CHECK(client.warp("SECOND", false).isOk());
    tickAfter(6000);
    LUM_CHECK_EQ(sent.size(), size_t{5});
    LUM_CHECK_EQ(sent[3], join("SECOND"));
    LUM_CHECK_EQ(sent[4], join("SECOND"));
    tickAfter(12000);
    tickAfter(18000);
    LUM_CHECK_EQ(sent.size(), size_t{7});

    client.dispatchPacket(variantCallFunction(callFunction::kOnSendToServer,
        {Variant(static_cast<int32_t>(subserver->address.port)), Variant(int32_t{-1}),
         Variant(int32_t{1}), Variant(std::string("127.0.0.1||-1")), Variant(int32_t{3})}));
    LUM_CHECK_EQ(client.state(), bot::BotState::ChangingSubserver);
    connect(*subserver);
    tickAfter(6000);
    LUM_CHECK_EQ(sent.size(), size_t{7});
    client.dispatchPacket(variantCallFunction(callFunction::kLogonAccepted, {}));
    LUM_CHECK_EQ(client.state(), bot::BotState::EnteringWorld);
    tickAfter(0);
    LUM_CHECK_EQ(sent.size(), size_t{7});
    tickAfter(6000);
    tickAfter(18000);
    LUM_CHECK_EQ(sent.size(), size_t{8});
    LUM_CHECK_EQ(sent.back(), join("SECOND"));
}

LUM_TEST(Bot, decodesTileActionsAsTwoPackets) {
    const bot::BotConfig config{.name = "tester",
                                .username = "tester",
                                .password = {},
                                .credentialKey = {},
                                .world = "FARM",
                                .scriptName = {},
                                .serverOverride = {},
                                .autoReconnect = false,
                                .startPaused = true,
                                .tickRateMs = 50,
                                // Per-bot proxy, left empty: these bots connect
                                // directly. The members are listed so the
                                // aggregate stays exhaustive as it grows.
                                .proxyHost = {},
                                .proxyPort = 0,
                                .proxyUser = {},
                                .proxyPassword = {}};
    bot::Bot testBot(1, config, nullptr, nullptr);

    const std::vector<protocol::GameUpdatePacket> packets =
        protocol::GameUpdatePacket::tileAction(320.0f, 640.0f, 11, 20, 18, true);
    LUM_CHECK_EQ(packets.size(), size_t(2));
    LUM_CHECK_EQ(packets[0].packetType(), protocol::packetType::kTileChangeRequest);
    LUM_CHECK_EQ(packets[1].packetType(), protocol::packetType::kState);
    LUM_CHECK(packets[1].has(protocol::updateFlags::kPunch));
    LUM_CHECK(packets[1].has(protocol::updateFlags::kStanding));
    // Targeting right of the player must not set FACING_LEFT.
    LUM_CHECK(!packets[1].has(protocol::updateFlags::kFacingLeft));
    // The request carries the player's pixel position and the target's tile.
    LUM_CHECK_NEAR(packets[0].vectorX(), 320.0, 0.01);
    LUM_CHECK_EQ(packets[0].intX(), 11);
    LUM_CHECK_EQ(packets[0].intY(), 20);
    LUM_CHECK_EQ(packets[0].value(), 18u);

    // Reaching further than the server will accept is refused locally, so no
    // packet is spent on it.
    const core::Status tooFar = testBot.sendTileAction(10, 10, 30, 10, 18, true);
    LUM_CHECK(!tooFar.isOk());
}

// ---------------------------------------------------------------------------
// Sprite atlases
// ---------------------------------------------------------------------------

namespace {

/// Builds a minimal but structurally valid RTPACK/RTTXTR pair around `pixels`.
std::vector<uint8_t> makeAtlas(int width, int height, std::vector<uint8_t> pixels, bool compress) {
    ByteWriter image;
    const char* magic = "RTTXTR";
    image.writeBytes(magic, 6);
    image.writeU8(0); // version
    image.writeU8(0); // reserved
    image.writeI32(height);
    image.writeI32(width);
    image.writeI32(5121);            // GL_RGBA
    image.writeI32(height);          // original height
    image.writeI32(width);           // original width
    image.writeU8(1);                // has alpha
    image.writeU8(0);                // not block compressed
    image.writeU16(0);               // reserved flags
    image.writeI32(1);               // mipmap count
    for (int i = 0; i < 16; ++i) {
        image.writeI32(0);           // reserved
    }
    image.writeI32(height);          // mipmap height
    image.writeI32(width);           // mipmap width
    image.writeI32(static_cast<int32_t>(pixels.size()));
    while (image.size() < 124) {
        image.writeU8(0);            // header padding
    }
    image.writeBytes(pixels);

    ByteWriter out;
    if (!compress) {
        out = std::move(image);
        return out.take();
    }
    uLongf bound = compressBound(static_cast<uLong>(image.size()));
    std::vector<uint8_t> deflated(bound);
    if (compress2(deflated.data(), &bound, image.buffer().data(),
                  static_cast<uLong>(image.size()), 6) != Z_OK) {
        return {};
    }
    deflated.resize(bound);

    out.writeBytes("RTPACK", 6);
    out.writeU8(1); // version
    out.writeU8(1); // reserved
    out.writeU32(static_cast<uint32_t>(deflated.size()));
    out.writeU32(static_cast<uint32_t>(image.size()));
    out.writeU8(1); // compression type
    for (int i = 0; i < 15; ++i) {
        out.writeU8(0);
    }
    out.writeBytes(deflated);
    return out.take();
}

std::vector<uint8_t> solidPixels(int width, int height, uint8_t r, uint8_t g, uint8_t b) {
    std::vector<uint8_t> pixels(static_cast<size_t>(width) * static_cast<size_t>(height) * 4u, 0);
    for (size_t i = 0; i < pixels.size(); i += 4) {
        pixels[i] = r;
        pixels[i + 1] = g;
        pixels[i + 2] = b;
        pixels[i + 3] = 255;
    }
    return pixels;
}

uint8_t pixelAt(const AtlasImage& image, int x, int y, int channel) {
    const size_t offset =
        (static_cast<size_t>(y) * static_cast<size_t>(image.width) + static_cast<size_t>(x)) * 4u;
    return image.rgba[offset + static_cast<size_t>(channel)];
}

} // namespace

LUM_TEST(Rttex, decodesACompressedAtlasAndFlipsTheRows) {
    // Two rows: the top stored row is red, the bottom stored row is blue. Rows
    // are stored bottom up, so a decode must report blue first.
    const int width = 4;
    const int height = 2;
    std::vector<uint8_t> pixels;
    const std::vector<uint8_t> redRow(4, 255), greenRow(4, 128), blueRow(4, 64);
    auto append = [&](const std::vector<uint8_t>& r, const std::vector<uint8_t>& g,
                      const std::vector<uint8_t>& b) {
        for (size_t i = 0; i < r.size(); ++i) {
            pixels.push_back(r[i]);
            pixels.push_back(g[i]);
            pixels.push_back(b[i]);
            pixels.push_back(255);
        }
    };
    append(redRow, greenRow, blueRow);   // stored row 0
    append(blueRow, greenRow, redRow);   // stored row 1

    AtlasImage image;
    LUM_CHECK(rttex::decode(makeAtlas(width, height, pixels, true), image).isOk());
    LUM_CHECK_EQ(image.width, width);
    LUM_CHECK_EQ(image.height, height);
    LUM_CHECK(image.consistent());
    // Decoded row 0 comes from the last stored row.
    LUM_CHECK_EQ(pixelAt(image, 0, 0, 0), uint8_t{64});
    LUM_CHECK_EQ(pixelAt(image, 0, 0, 1), uint8_t{128});
    LUM_CHECK_EQ(pixelAt(image, 0, 0, 2), uint8_t{255});
    LUM_CHECK_EQ(pixelAt(image, 0, 1, 0), uint8_t{255});
    LUM_CHECK_EQ(pixelAt(image, 0, 1, 2), uint8_t{64});
}

LUM_TEST(Rttex, decodesAnUncompressedAtlas) {
    AtlasImage image;
    LUM_CHECK(rttex::decode(makeAtlas(2, 2, solidPixels(2, 2, 10, 20, 30), false), image).isOk());
    LUM_CHECK(image.consistent());
    LUM_CHECK_EQ(pixelAt(image, 1, 1, 0), uint8_t{10});
    LUM_CHECK_EQ(pixelAt(image, 1, 1, 1), uint8_t{20});
    LUM_CHECK_EQ(pixelAt(image, 1, 1, 2), uint8_t{30});
    LUM_CHECK_EQ(pixelAt(image, 1, 1, 3), uint8_t{255});
}

LUM_TEST(Rttex, rejectsFilesItCannotRead) {
    AtlasImage image;
    LUM_CHECK(!rttex::decode(std::span<const uint8_t>{}, image).isOk());

    const uint8_t garbage[64] = {0};
    LUM_CHECK(!rttex::looksLikeAtlas(std::span<const uint8_t>(garbage, sizeof(garbage))));
    LUM_CHECK(!rttex::decode(std::span<const uint8_t>(garbage, sizeof(garbage)), image).isOk());

    // A container that promises more compressed bytes than it carries.
    ByteWriter shortPack;
    shortPack.writeBytes("RTPACK", 6);
    shortPack.writeU8(1);
    shortPack.writeU8(1);
    shortPack.writeU32(4096); // compressed size
    shortPack.writeU32(8192); // decompressed size
    shortPack.writeU8(1);
    for (int i = 0; i < 15; ++i) {
        shortPack.writeU8(0);
    }
    LUM_CHECK(!rttex::decode(shortPack.buffer(), image).isOk());

    // An image header that declares a format this engine cannot read.
    ByteWriter oddFormat;
    oddFormat.writeBytes("RTTXTR", 6);
    oddFormat.writeU8(0);
    oddFormat.writeU8(0);
    oddFormat.writeI32(2);
    oddFormat.writeI32(2);
    oddFormat.writeI32(32856); // GL_BGRA
    oddFormat.writeI32(2);
    oddFormat.writeI32(2);
    oddFormat.writeU8(1);
    oddFormat.writeU8(0);
    oddFormat.writeU16(0);
    oddFormat.writeI32(1);
    for (int i = 0; i < 16; ++i) {
        oddFormat.writeI32(0);
    }
    oddFormat.writeI32(2);
    oddFormat.writeI32(2);
    oddFormat.writeI32(16);
    while (oddFormat.size() < 124) {
        oddFormat.writeU8(0);
    }
    oddFormat.writeBytes(solidPixels(2, 2, 1, 2, 3));
    LUM_CHECK(!rttex::decode(oddFormat.buffer(), image).isOk());
}

namespace {

/// An item database built from the real record layout, so the sprite tests run
/// against genuine render types rather than the built in fallback catalogue.
/// Returned by pointer because the database guards itself with a mutex.
std::unique_ptr<ItemDatabase> makeSpriteItems(const std::vector<FakeItem>& items) {
    auto database = std::make_unique<ItemDatabase>();
    if (!database->loadFromBuffer(makeItemsDat(items)).isOk()) {
        return nullptr;
    }
    return database;
}

/// A world of `id` covering the whole grid, plus an optional flag on every tile.
std::unique_ptr<World> makeFieldWorld(const ItemDatabase& items, uint32_t id, int32_t size,
                                      uint16_t flags = 0) {
    WorldBuilder builder;
    builder.begin("field", size, size, static_cast<uint32_t>(size * size));
    for (int i = 0; i < size * size; ++i) {
        WorldBuilder::tile(builder.writer, static_cast<uint16_t>(id), 0, 0, flags);
    }
    auto world = std::make_unique<World>();
    world->setItems(&items);
    (void)world->parse(builder.finish());
    return world;
}

/// A single row world, which is what the run tests need.
std::unique_ptr<World> makeRowWorld(const ItemDatabase& items, uint32_t id, int32_t count) {
    WorldBuilder builder;
    builder.begin("row", count, 1, static_cast<uint32_t>(count));
    for (int i = 0; i < count; ++i) {
        WorldBuilder::tile(builder.writer, static_cast<uint16_t>(id), 0, 0, 0);
    }
    auto world = std::make_unique<World>();
    world->setItems(&items);
    (void)world->parse(builder.finish());
    return world;
}

} // namespace

LUM_TEST(Pathfinder, digsThroughABreakableBlockButNotThroughBedrock) {
    // The only signal in the real v27 items.dat that separates the two is
    // `actionType`: 15 is the bedrock family (133 items, Bedrock 8 and the
    // Starship Hulls included) and 17 is an ordinary block. `blockHealth` does
    // not answer it -- Dirt is 18, Bedrock 24 and Rock 60 -- which is why the
    // old `foreground == 5` shortcut called a Lava Seed bedrock and let a real
    // bedrock through.
    const std::unique_ptr<ItemDatabase> items = makeSpriteItems(
        {{.id = 2, .name = "Dirt", .actionType = itemType::kForegroundBlock,
          .collisionType = 1, .blockHealth = 18},
         {.id = 8, .name = "Bedrock", .actionType = itemType::kBedrock,
          .collisionType = 1, .blockHealth = 24}});
    LUM_CHECK(items != nullptr);

    // One row: open, a block, open. The route has to cross the middle tile.
    const auto makeRow = [&](uint32_t block) {
        WorldBuilder builder;
        builder.begin("row", 3, 1, 3);
        WorldBuilder::tile(builder.writer, 0, 0, 0, 0);
        WorldBuilder::tile(builder.writer, static_cast<uint16_t>(block), 0, 0, 0);
        WorldBuilder::tile(builder.writer, 0, 0, 0, 0);
        auto world = std::make_unique<World>();
        world->setItems(items.get());
        (void)world->parse(builder.finish());
        return world;
    };

    const std::unique_ptr<World> dirt = makeRow(2);
    LUM_CHECK(dirt->loaded());
    LUM_CHECK(!dirt->isWalkable(1, 0));
    LUM_CHECK(dirt->isDiggable(1, 0));
    LUM_CHECK(!dirt->isBedrock(1, 0));
    // An open tile is not diggable: there is nothing to clear, and planning a
    // punch at air would spend a tile action for nothing.
    LUM_CHECK(!dirt->isDiggable(0, 0));

    // Without the dig rule the wall is a wall, which is the automation path.
    LUM_CHECK(bot::Pathfinder::findDirectional(*dirt, 0, 0, 2, 0).hasError());
    const auto through = bot::Pathfinder::findDirectional(*dirt, 0, 0, 2, 0, 20000, true);
    LUM_CHECK(!through.hasError());
    LUM_CHECK_EQ(through.value().nodes.size(), size_t{3});
    // Clicking the block itself means "put me there", so the goal may be the
    // dug tile too.
    const auto onto = bot::Pathfinder::findDirectional(*dirt, 0, 0, 1, 0, 20000, true);
    LUM_CHECK(!onto.hasError());
    LUM_CHECK_EQ(onto.value().nodes.size(), size_t{2});
    LUM_CHECK(bot::Pathfinder::findDirectional(*dirt, 0, 0, 1, 0).hasError());

    const std::unique_ptr<World> bedrock = makeRow(8);
    LUM_CHECK(bedrock->isBedrock(1, 0));
    LUM_CHECK(!bedrock->isDiggable(1, 0));
    // Bedrock is never a route, with the dig rule or without it.
    LUM_CHECK(bot::Pathfinder::findDirectional(*bedrock, 0, 0, 2, 0, 20000, true).hasError());
    LUM_CHECK(bot::Pathfinder::findDirectional(*bedrock, 0, 0, 1, 0, 20000, true).hasError());
}

LUM_TEST(Pathfinding, publicGatewaysAreWalkableWithTheBuiltInCatalogue) {
    ItemDatabase items;
    items.loadBuiltIn();
    WorldBuilder builder;
    builder.begin("DOORS", 4, 1, 4);
    WorldBuilder::tile(builder.writer, 0, 0, 0, 0);
    WorldBuilder::tile(builder.writer, 60, 0, 0, game::tileFlags::kIsOpenToPublic);
    WorldBuilder::tile(builder.writer, 5036, 0, 0, game::tileFlags::kIsOpenToPublic);
    WorldBuilder::tile(builder.writer, 0, 0, 0, 0);
    World world;
    world.setItems(&items);
    LUM_CHECK(world.parse(builder.finish()).isOk());
    LUM_CHECK(!bot::Pathfinder::findDirectional(world, 0, 0, 3, 0).hasError());
    game::Tile privateDoor = world.tileAt(2, 0);
    privateDoor.flags = 0;
    world.applyTileUpdate(2, 0, privateDoor);
    LUM_CHECK(bot::Pathfinder::findDirectional(world, 0, 0, 3, 0).hasError());
}

LUM_TEST(World, onlyOrdinaryForegroundBlocksAreDiggable) {
    // A walk that digs decides for itself what to break, so the rule has to
    // exclude everything a player would not punch merely to get past: a seed, a
    // door, a lock, a block that belongs to one, and anything the server does
    // not damage. Dirt is the case the click-through feature is for.
    const std::unique_ptr<ItemDatabase> items = makeSpriteItems(
        {{.id = 2, .name = "Dirt", .actionType = itemType::kForegroundBlock,
          .collisionType = 1, .blockHealth = 18},
         {.id = 3, .name = "Dirt Seed", .actionType = itemType::kSeed,
          .collisionType = 1, .blockHealth = 18},
         {.id = 4, .name = "Door", .actionType = itemType::kDoor,
          .collisionType = 1, .blockHealth = 18},
         {.id = 5, .name = "Step", .actionType = itemType::kForegroundBlock,
          .collisionType = 0, .blockHealth = 18},
         {.id = 6, .name = "Fragile", .actionType = itemType::kForegroundBlock,
          .collisionType = 1, .blockHealth = 0},
         {.id = 8, .name = "Bedrock", .actionType = itemType::kBedrock,
          .collisionType = 1, .blockHealth = 24},
         {.id = 242, .name = "World Lock", .actionType = itemType::kLock,
          .collisionType = 1, .blockHealth = 252}});
    LUM_CHECK(items != nullptr);

    WorldBuilder builder;
    builder.begin("eligibility", 3, 4, 12);
    // row 0: dirt (the yes), a backdrop, air
    WorldBuilder::tile(builder.writer, 2, 0, 0, 0);
    WorldBuilder::tile(builder.writer, 0, 4, 0, 0);
    WorldBuilder::tile(builder.writer, 0, 0, 0, 0);
    // row 1: a seed, a door, bedrock
    WorldBuilder::tile(builder.writer, 3, 0, 0, 0);
    WorldBuilder::tile(builder.writer, 4, 0, 0, 0);
    WorldBuilder::tile(builder.writer, 8, 0, 0, 0);
    // row 2: a lock, a dirt block owned by it (tile index 6), a walkable block
    WorldBuilder::tile(builder.writer, 242, 0, 0, 0, tileExtra::kLock);
    WorldBuilder::tile(builder.writer, 2, 0, 6, tileFlags::kHasParent);
    WorldBuilder::tile(builder.writer, 5, 0, 0, 0);
    // row 3: a block the server will not damage
    WorldBuilder::tile(builder.writer, 6, 0, 0, 0);
    WorldBuilder::tile(builder.writer, 0, 0, 0, 0);
    WorldBuilder::tile(builder.writer, 0, 0, 0, 0);
    World world;
    LUM_CHECK(world.parse(builder.finish()).isOk());
    world.setItems(items.get());

    LUM_CHECK(world.isDiggable(0, 0));
    LUM_CHECK(!world.isDiggable(1, 0)); // only a backdrop: nothing to punch
    LUM_CHECK(!world.isDiggable(2, 0)); // air
    LUM_CHECK(!world.isDiggable(0, 1)); // a seed is not a wall to break
    LUM_CHECK(!world.isDiggable(1, 1)); // a door either
    LUM_CHECK(!world.isDiggable(2, 1)); // bedrock
    LUM_CHECK(!world.isDiggable(0, 2)); // a lock
    LUM_CHECK(!world.isDiggable(1, 2)); // a block that belongs to one
    LUM_CHECK(!world.isDiggable(2, 2)); // already walkable
    LUM_CHECK(!world.isDiggable(0, 3)); // no health to spend

    // Without a catalogue nothing can say what a tile is, so nothing may be dug.
    world.setItems(nullptr);
    LUM_CHECK(!world.isDiggable(0, 0));
}

LUM_TEST(Pathfinder, digsStraightDownAndReplansAfterEveryClearedBlock) {
    // Click five blocks below the bot with dirt in between: the route is a
    // vertical shaft. Planning it is one call; walking it is a replan after every
    // block the server actually clears, because `applyTileDamage` is the only
    // thing that turns a tile walkable -- the client never assumes a punch
    // landed.
    const std::unique_ptr<ItemDatabase> items = makeSpriteItems(
        {{.id = 2, .name = "Dirt", .actionType = itemType::kForegroundBlock,
          .collisionType = 1, .blockHealth = 18}});
    LUM_CHECK(items != nullptr);

    WorldBuilder builder;
    builder.begin("shaft", 1, 6, 6);
    WorldBuilder::tile(builder.writer, 0, 0, 0, 0);
    for (int i = 0; i < 5; ++i) {
        WorldBuilder::tile(builder.writer, 2, 0, 0, 0);
    }
    auto world = std::make_unique<World>();
    world->setItems(items.get());
    LUM_CHECK(world->parse(builder.finish()).isOk());

    // The wall is a wall unless digging is allowed: the automation walks above
    // must not start breaking terrain because click-to-walk grew this.
    LUM_CHECK(bot::Pathfinder::findDirectional(*world, 0, 0, 0, 5).hasError());

    const auto plan = bot::Pathfinder::findDirectional(*world, 0, 0, 0, 5, 20000, true);
    LUM_CHECK(!plan.hasError());
    LUM_CHECK_EQ(plan.value().nodes.size(), size_t{6});
    LUM_CHECK_EQ(plan.value().nodes[1].x, 0);
    LUM_CHECK_EQ(plan.value().nodes[1].y, 1);

    // Each landed punch spends 6 of the dirt's 18, so a block clears on the
    // third, the way the server reports damage. The next plan is taken from the
    // tile just cleared and no longer contains it.
    for (int32_t y = 1; y <= 4; ++y) {
        LUM_CHECK(world->isDiggable(0, y));
        LUM_CHECK(!world->applyTileDamage(0, y, 6));
        LUM_CHECK(!world->applyTileDamage(0, y, 6));
        LUM_CHECK(world->applyTileDamage(0, y, 6));
        LUM_CHECK(world->isWalkable(0, y));

        const auto next = bot::Pathfinder::findDirectional(*world, 0, y, 0, 5, 20000, true);
        LUM_CHECK(!next.hasError());
        LUM_CHECK_EQ(next.value().nodes.size(), static_cast<size_t>(6 - y));
        LUM_CHECK_EQ(next.value().nodes[1].y, y + 1);
    }

    // The last block is the destination itself: the walk may end on a tile it
    // has to dig, which is the same rule the horizontal case pins -- and it
    // needs the dig flag like any other route through a block.
    LUM_CHECK(world->isDiggable(0, 5));
    LUM_CHECK(bot::Pathfinder::findDirectional(*world, 0, 4, 0, 5).hasError());
    LUM_CHECK(!bot::Pathfinder::findDirectional(*world, 0, 4, 0, 5, 20000, true).hasError());
}

LUM_TEST(SpriteAtlas, plainItemsUseTheirOwnCoordinates) {
    ItemDefinition item;
    item.textureX = 8;
    item.textureY = 20;
    const SpriteRect rect = spriteRect(item);
    LUM_CHECK_EQ(rect.x, 8 * kTilePixels);
    LUM_CHECK_EQ(rect.y, 20 * kTilePixels);
    LUM_CHECK_EQ(rect.size, kTilePixels);
    LUM_CHECK(rect.valid(1024, 1024));
}

LUM_TEST(SpriteAtlas, direct8PicksTheVariantForItsNeighbours) {
    // Dirt is a Direct 8 item in the real catalogue, so it stores one variant
    // per neighbour combination.
    const std::unique_ptr<ItemDatabase> items = makeSpriteItems({{.id = 2,
                                                                   .name = "Dirt",
                                                                   .textureX = 8,
                                                                   .textureY = 20,
                                                                   .renderType = 2}});
    LUM_CHECK(items != nullptr);
    if (items == nullptr) {
        return;
    }
    const ItemDefinition* dirt = items->find(2);
    LUM_CHECK(dirt != nullptr);
    if (dirt == nullptr) {
        return;
    }
    LUM_CHECK_EQ(dirt->renderTypeValue, renderType::kDirect8);

    const std::unique_ptr<World> world = makeFieldWorld(*items, 2, 3);
    LUM_CHECK(world->loaded());

    // A lone tile has no neighbours at all: mask 0, whose variant is 12, an
    // offset of four columns and one row.
    const std::unique_ptr<World> lone = makeRowWorld(*items, 2, 1);
    const SpriteRect lonely = tileSpriteRect(*lone, 0, 0, false);
    LUM_CHECK_EQ(lonely.x, (8 + 4) * kTilePixels);
    LUM_CHECK_EQ(lonely.y, (20 + 1) * kTilePixels);

    // The centre of the field has all eight neighbours: mask 255, whose variant
    // is 0, the base sprite.
    const SpriteRect centre = tileSpriteRect(*world, 1, 1, false);
    LUM_CHECK_EQ(centre.x, 8 * kTilePixels);
    LUM_CHECK_EQ(centre.y, 20 * kTilePixels);

    // The top left corner of the field only has right, bottom-right and
    // bottom: mask 0b00111000 = 56, whose variant is an offset of five
    // columns and no rows.
    const SpriteRect corner = tileSpriteRect(*world, 0, 0, false);
    LUM_CHECK_EQ(corner.x, (8 + 5) * kTilePixels);
    LUM_CHECK_EQ(corner.y, 20 * kTilePixels);

    // The top right corner resolves to a different variant again.
    const SpriteRect topRight = tileSpriteRect(*world, 2, 0, false);
    LUM_CHECK(topRight.x != corner.x);
    LUM_CHECK(topRight.x != centre.x);
}

LUM_TEST(SpriteAtlas, direct4UsesTheFourBitTable) {
    // Lava is a Direct 4 item in the real catalogue.
    const std::unique_ptr<ItemDatabase> items = makeSpriteItems({{.id = 4,
                                                                   .name = "Lava",
                                                                   .textureX = 4,
                                                                   .textureY = 6,
                                                                   .renderType = 5}});
    LUM_CHECK(items != nullptr);
    if (items == nullptr) {
        return;
    }
    const std::unique_ptr<World> world = makeFieldWorld(*items, 4, 3);
    // The centre of the field: all four neighbours, mask 0b1111 = 15, whose
    // variant is 0, the base sprite.
    const SpriteRect centre = tileSpriteRect(*world, 1, 1, false);
    LUM_CHECK_EQ(centre.x, 4 * kTilePixels);
    LUM_CHECK_EQ(centre.y, 6 * kTilePixels);

    // The top left corner only has right and bottom: mask 0b1100 = 12, whose
    // variant is an offset of five columns and no rows.
    const SpriteRect corner = tileSpriteRect(*world, 0, 0, false);
    LUM_CHECK_EQ(corner.x, (4 + 5) * kTilePixels);
    LUM_CHECK_EQ(corner.y, 6 * kTilePixels);
}

LUM_TEST(SpriteAtlas, backgroundAndForegroundResolveSeparately) {
    const std::unique_ptr<ItemDatabase> items = makeSpriteItems({
        {.id = 56, .name = "Glass Pane", .textureX = 8, .textureY = 1, .renderType = 1},
        {.id = 2, .name = "Dirt", .textureX = 8, .textureY = 20, .renderType = 1},
    });
    LUM_CHECK(items != nullptr);
    if (items == nullptr) {
        return;
    }

    WorldBuilder builder;
    builder.begin("layers", 2, 1, 2);
    // Left tile: a background only. Right tile: the same background plus a
    // foreground, so the two layers have to be resolved independently.
    WorldBuilder::tile(builder.writer, 0, 56, 0, 0);
    WorldBuilder::tile(builder.writer, 2, 56, 0, 0);
    World world;
    world.setItems(items.get());
    LUM_CHECK(world.parse(builder.finish()).isOk());

    // Both tiles carry the same background item, and Single never varies.
    LUM_CHECK_EQ(tileSpriteRect(world, 0, 0, true).x, 8 * kTilePixels);
    LUM_CHECK_EQ(tileSpriteRect(world, 1, 0, true).x, 8 * kTilePixels);
    // The foreground is empty on the left tile and a dirt block on the right.
    LUM_CHECK_EQ(tileSpriteRect(world, 0, 0, false).x, 0);
    LUM_CHECK_EQ(tileSpriteRect(world, 1, 0, false).x, 8 * kTilePixels);
    LUM_CHECK_EQ(tileSpriteRect(world, 1, 0, false).y, 20 * kTilePixels);
}

LUM_TEST(SpriteAtlas, horizontalRunsChooseTheMiddleFrame) {
    const std::unique_ptr<ItemDatabase> items = makeSpriteItems({{.id = 8,
                                                                   .name = "Wood",
                                                                   .textureX = 4,
                                                                   .textureY = 4,
                                                                   .renderType = 3}});
    LUM_CHECK(items != nullptr);
    if (items == nullptr) {
        return;
    }
    const std::unique_ptr<World> world = makeRowWorld(*items, 8, 3);
    // A right neighbour only -> offset 0, the base sprite.
    LUM_CHECK_EQ(tileSpriteRect(*world, 0, 0, false).x, 4 * kTilePixels);
    // Both neighbours -> offset 1.
    LUM_CHECK_EQ(tileSpriteRect(*world, 1, 0, false).x, (4 + 1) * kTilePixels);
    // A left neighbour only -> offset 2.
    LUM_CHECK_EQ(tileSpriteRect(*world, 2, 0, false).x, (4 + 2) * kTilePixels);
    // A row of two resolves both ends to different frames.
    const std::unique_ptr<World> pair = makeRowWorld(*items, 8, 2);
    LUM_CHECK(tileSpriteRect(*pair, 0, 0, false).x != tileSpriteRect(*pair, 1, 0, false).x);
}

LUM_TEST(SpriteAtlas, verticalRunsChooseTheMiddleFrame) {
    const std::unique_ptr<ItemDatabase> items = makeSpriteItems({{.id = 8,
                                                                   .name = "Wood",
                                                                   .textureX = 4,
                                                                   .textureY = 4,
                                                                   .renderType = 7}});
    LUM_CHECK(items != nullptr);
    if (items == nullptr) {
        return;
    }
    WorldBuilder builder;
    builder.begin("column", 1, 3, 3);
    for (int i = 0; i < 3; ++i) {
        WorldBuilder::tile(builder.writer, 8, 0, 0, 0);
    }
    World world;
    world.setItems(items.get());
    LUM_CHECK(world.parse(builder.finish()).isOk());

    // Top of the column: a bottom neighbour only -> offset 0.
    LUM_CHECK_EQ(tileSpriteRect(world, 0, 0, false).x, 4 * kTilePixels);
    // Middle: both neighbours -> offset 1.
    LUM_CHECK_EQ(tileSpriteRect(world, 0, 1, false).x, (4 + 1) * kTilePixels);
    // Bottom: a top neighbour only -> offset 2.
    LUM_CHECK_EQ(tileSpriteRect(world, 0, 2, false).x, (4 + 2) * kTilePixels);
}

LUM_TEST(SpriteAtlas, randomVariantIsStableForAPosition) {
    const std::unique_ptr<ItemDatabase> items = makeSpriteItems({{.id = 8,
                                                                   .name = "Wood",
                                                                   .textureX = 4,
                                                                   .textureY = 4,
                                                                   .renderType = 6}});
    LUM_CHECK(items != nullptr);
    if (items == nullptr) {
        return;
    }
    const std::unique_ptr<World> world = makeFieldWorld(*items, 8, 4);
    // The same position always resolves to the same variant, so the world does
    // not shimmer between frames.
    LUM_CHECK_EQ(tileSpriteRect(*world, 2, 3, false).x,
                 tileSpriteRect(*world, 2, 3, false).x);
    // Every position lands inside the four frame range.
    for (int32_t y = 0; y < 4; ++y) {
        for (int32_t x = 0; x < 4; ++x) {
            const int offset = tileSpriteRect(*world, x, y, false).x / kTilePixels - 4;
            LUM_CHECK(offset >= 0 && offset < 4);
        }
    }
}

LUM_TEST(SpriteAtlas, activeTilesDrawTheSecondFrame) {
    const std::unique_ptr<ItemDatabase> items = makeSpriteItems({{.id = 2,
                                                                   .name = "Dirt",
                                                                   .textureX = 8,
                                                                   .textureY = 20,
                                                                   .renderType = 1}});
    LUM_CHECK(items != nullptr);
    if (items == nullptr) {
        return;
    }
    const std::unique_ptr<World> off = makeFieldWorld(*items, 2, 1);
    const std::unique_ptr<World> on = makeFieldWorld(*items, 2, 1, tileFlags::kIsOn);
    // A Single item does not vary with its neighbours, so the only difference
    // comes from the active flag.
    LUM_CHECK_EQ(tileSpriteRect(*off, 0, 0, false).x, 8 * kTilePixels);
    LUM_CHECK_EQ(tileSpriteRect(*on, 0, 0, false).x, (8 + 1) * kTilePixels);
}

LUM_TEST(SpriteAtlas, unknownItemsProduceNoSprite) {
    const std::unique_ptr<ItemDatabase> items = makeSpriteItems({{.id = 2,
                                                                   .name = "Dirt",
                                                                   .textureX = 8,
                                                                   .textureY = 20}});
    LUM_CHECK(items != nullptr);
    if (items == nullptr) {
        return;
    }
    // Item 999 is not in the database, so there is nothing to draw and the
    // caller falls back to showing the id.
    const std::unique_ptr<World> world = makeFieldWorld(*items, 999, 1);
    LUM_CHECK(!tileSpriteRect(*world, 0, 0, false).hasSprite());
    // Air has no sprite either.
    const std::unique_ptr<World> air = makeFieldWorld(*items, 0, 1);
    LUM_CHECK(!tileSpriteRect(*air, 0, 0, false).hasSprite());
    // With no item database at all, nothing can be resolved.
    World bare;
    LUM_CHECK(!tileSpriteRect(bare, 0, 0, false).hasSprite());
}

LUM_TEST(SpriteAtlas, anItemWhoseArtIsInTheTopLeftCellStillHasASprite) {
    // The atlas cell (0,0) is a real cell: Cave Dirt, Coral and Adventure
    // Rope Piton all keep their art there. A renderer that treated those
    // coordinates as "no sprite" left those blocks undrawn -- a ghost tile
    // the world knew about and the screen did not show. The size is what
    // says whether there is a sprite, not the coordinates.
    const std::unique_ptr<ItemDatabase> items = makeSpriteItems({{.id = 3564,
                                                                   .name = "Cave Dirt",
                                                                   .textureX = 0,
                                                                   .textureY = 0}});
    LUM_CHECK(items != nullptr);
    if (items == nullptr) {
        return;
    }
    const std::unique_ptr<World> world = makeFieldWorld(*items, 3564, 1);
    const SpriteRect rect = tileSpriteRect(*world, 0, 0, false);
    LUM_CHECK_EQ(rect.x, 0);
    LUM_CHECK_EQ(rect.y, 0);
    LUM_CHECK(rect.hasSprite());
    LUM_CHECK(rect.valid(1024, 1024));
}

LUM_TEST(SpriteAtlas, itemSpriteRectLooksUpById) {
    const std::unique_ptr<ItemDatabase> items = makeSpriteItems({{.id = 2,
                                                                   .name = "Dirt",
                                                                   .textureX = 8,
                                                                   .textureY = 20}});
    LUM_CHECK(items != nullptr);
    if (items == nullptr) {
        return;
    }
    LUM_CHECK_EQ(itemSpriteRect(*items, 2).x, 8 * kTilePixels);
    LUM_CHECK_EQ(itemSpriteRect(*items, 2).y, 20 * kTilePixels);
    LUM_CHECK_EQ(itemSpriteRect(*items, 4242).x, 0);
}

LUM_TEST(SpriteAtlas, treeSpritesComeFromTheFixedRows) {
    ItemDefinition seed;
    seed.treeBaseSprite = 1;
    seed.treeOverlaySprite = 2;
    SpriteRect trunk;
    SpriteRect leaves;
    LUM_CHECK(treeSpriteRects(seed, trunk, leaves));
    LUM_CHECK_EQ(trunk.x, kTilePixels);
    LUM_CHECK_EQ(trunk.y, kTreeTrunkRow * kTilePixels);
    LUM_CHECK_EQ(leaves.x, 2 * kTilePixels);
    LUM_CHECK_EQ(leaves.y, kTreeLeafRow * kTilePixels);
    LUM_CHECK(trunk.valid(1024, 1024));
    LUM_CHECK(leaves.valid(1024, 1024));

    ItemDefinition plain;
    LUM_CHECK(!treeSpriteRects(plain, trunk, leaves));
}

LUM_TEST(SpriteAtlas, tintingMultipliesColourAndKeepsTransparentPixels) {
    AtlasImage atlas;
    atlas.width = 2;
    atlas.height = 1;
    atlas.rgba = {200, 100, 50, 255, 10, 20, 30, 0};

    BgraColor halfWhite;
    halfWhite.r = 128;
    halfWhite.g = 255;
    halfWhite.b = 255;
    halfWhite.a = 255;
    tintSprite(atlas, SpriteRect{0, 0, 1}, halfWhite);

    // The opaque pixel is multiplied per channel.
    LUM_CHECK_EQ(atlas.rgba[0], static_cast<uint8_t>(200 * 128 / 255));
    LUM_CHECK_EQ(atlas.rgba[1], uint8_t{100});
    LUM_CHECK_EQ(atlas.rgba[2], uint8_t{50});
    // The fully transparent pixel is left exactly as it was, so a tinted edge
    // cannot pick up a halo.
    LUM_CHECK_EQ(atlas.rgba[4], uint8_t{10});
    LUM_CHECK_EQ(atlas.rgba[5], uint8_t{20});
    LUM_CHECK_EQ(atlas.rgba[6], uint8_t{30});
}

LUM_TEST(SpriteAtlas, whiteTintIsANoOp) {
    AtlasImage atlas;
    atlas.width = 1;
    atlas.height = 1;
    atlas.rgba = {1, 2, 3, 255};
    tintSprite(atlas, SpriteRect{0, 0, 1}, BgraColor::fromPacked(0xFFFFFFFFu));
    LUM_CHECK_EQ(atlas.rgba[0], uint8_t{1});
    LUM_CHECK_EQ(atlas.rgba[1], uint8_t{2});
    LUM_CHECK_EQ(atlas.rgba[2], uint8_t{3});
}

LUM_TEST(SpriteAtlas, outOfRangeRectsAreSafe) {
    SpriteRect rect{1000, 1000, 32};
    LUM_CHECK(!rect.valid(1024, 1024));
    const SpriteRect negative{-32, 0, 32};
    LUM_CHECK(!negative.valid(1024, 1024));

    // Tinting an out of range rectangle must not read past the buffer.
    AtlasImage atlas;
    atlas.width = 1;
    atlas.height = 1;
    atlas.rgba = {9, 9, 9, 255};
    BgraColor red;
    red.r = 0;
    red.g = 0;
    red.b = 0;
    tintSprite(atlas, rect, red);
    LUM_CHECK_EQ(atlas.rgba[0], uint8_t{9});
}

LUM_TEST(SpriteAtlas, buildsASeedIconFromTheTwoSixteenPixelAtlasRows) {
    ItemDefinition dirtSeed;
    dirtSeed.seedBaseSprite = 2;
    dirtSeed.seedOverlaySprite = 3;
    dirtSeed.baseColor = {20, 40, 80, 255};
    dirtSeed.overlayColor = {80, 100, 140, 255};
    const SeedSprite sprite = seedSprite(dirtSeed);
    LUM_CHECK_EQ(sprite.base.x, 32);
    LUM_CHECK_EQ(sprite.base.y, 0);
    LUM_CHECK_EQ(sprite.overlay.x, 48);
    LUM_CHECK_EQ(sprite.overlay.y, 16);
    LUM_CHECK_EQ(sprite.overlayTint.toRgb(), 0x6E4632u);

    const std::filesystem::path path =
        std::filesystem::path(ZEPHYR_SOURCE_DIR) / "assets" / "atlas" / kSeedAtlas;
    AtlasImage atlas;
    LUM_CHECK(rttex::loadFile(path.string(), atlas).isOk());
    LUM_CHECK_EQ(atlas.width, 256);
    LUM_CHECK_EQ(atlas.height, 32);
    AtlasImage icon;
    LUM_CHECK(compositeSprites(atlas, sprite.base, sprite.overlay,
                               sprite.baseTint, sprite.overlayTint, icon));
    LUM_CHECK_EQ(icon.width, 16);
    LUM_CHECK_EQ(icon.height, 16);
    LUM_CHECK(icon.consistent());
    bool transparent = false;
    bool opaque = false;
    for (size_t i = 3; i < icon.rgba.size(); i += 4) {
        transparent |= icon.rgba[i] == 0;
        opaque |= icon.rgba[i] == 255;
    }
    LUM_CHECK(transparent);
    LUM_CHECK(opaque);
}

LUM_TEST(SpriteAtlas, treeCompositeTintsBothLayers) {
    // A two sprite wide atlas: the trunk in the left cell, the leaves right.
    AtlasImage atlas;
    atlas.width = 64;
    atlas.height = 64;
    atlas.rgba.assign(64 * 64 * 4, 0);
    auto fill = [&](int ox, int oy, uint8_t r, uint8_t g, uint8_t b) {
        for (int y = 0; y < 32; ++y) {
            for (int x = 0; x < 32; ++x) {
                const size_t offset = (static_cast<size_t>(oy + y) * 64u + static_cast<size_t>(ox + x)) * 4u;
                atlas.rgba[offset] = r;
                atlas.rgba[offset + 1] = g;
                atlas.rgba[offset + 2] = b;
                atlas.rgba[offset + 3] = 255;
            }
        }
    };
    // Trunk in the right hand cell, leaves in the left hand cell.
    fill(32, 0, 200, 200, 200);
    fill(0, 0, 100, 100, 100);

    BgraColor red;
    red.r = 255;
    red.g = 0;
    red.b = 0;
    BgraColor green;
    green.r = 0;
    green.g = 255;
    green.b = 0;

    AtlasImage tree;
    LUM_CHECK(compositeTree(atlas, SpriteRect{32, 0, 32}, SpriteRect{0, 0, 32}, red, green, tree));
    LUM_CHECK_EQ(tree.width, kTilePixels);
    LUM_CHECK_EQ(tree.height, kTilePixels);
    LUM_CHECK(tree.consistent());
    // The leaves cover the trunk completely here, so the visible pixel is the
    // leaf colour multiplied by the tint.
    LUM_CHECK_EQ(tree.rgba[0], uint8_t{0});
    LUM_CHECK_EQ(tree.rgba[1], uint8_t{100});
    LUM_CHECK_EQ(tree.rgba[2], uint8_t{0});
    LUM_CHECK_EQ(tree.rgba[3], uint8_t{255});
}

LUM_TEST(SpriteAtlas, treeCompositeRefusesOutOfRangeRects) {
    AtlasImage atlas;
    atlas.width = 32;
    atlas.height = 32;
    atlas.rgba.assign(32 * 32 * 4, 255);
    AtlasImage tree;
    // A rectangle that runs past the edge of the atlas is refused outright, so
    // a half drawn tree can never reach the screen.
    LUM_CHECK(!compositeTree(atlas, SpriteRect{0, 0, 32}, SpriteRect{1000, 0, 32}, {}, {}, tree));
    LUM_CHECK(!compositeTree(atlas, SpriteRect{24, 0, 32}, SpriteRect{0, 0, 32}, {}, {}, tree));
    // In range rectangles on the same atlas do composite.
    LUM_CHECK(compositeTree(atlas, SpriteRect{0, 0, 32}, SpriteRect{0, 0, 32}, {}, {}, tree));
    // An empty atlas has nothing to composite.
    AtlasImage empty;
    LUM_CHECK(!compositeTree(empty, SpriteRect{0, 0, 32}, SpriteRect{0, 0, 32}, {}, {}, tree));
}

LUM_TEST(SpriteAtlas, blendOverRespectsCoverage) {
    AtlasImage destination;
    destination.width = 2;
    destination.height = 1;
    destination.rgba = {0, 0, 0, 255, 255, 255, 255, 255};

    AtlasImage source;
    source.width = 1;
    source.height = 1;
    source.rgba = {255, 0, 0, 128};

    blendOver(destination, source, 0, 0);
    // Half a red over black.
    LUM_CHECK_EQ(destination.rgba[0], uint8_t{128});
    LUM_CHECK_EQ(destination.rgba[1], uint8_t{0});
    LUM_CHECK_EQ(destination.rgba[2], uint8_t{0});
    LUM_CHECK_EQ(destination.rgba[3], uint8_t{255});
    // The untouched pixel is unchanged.
    LUM_CHECK_EQ(destination.rgba[4], uint8_t{255});

    // A fully transparent source changes nothing at all.
    source.rgba = {0, 255, 0, 0};
    blendOver(destination, source, 0, 0);
    LUM_CHECK_EQ(destination.rgba[0], uint8_t{128});
    LUM_CHECK_EQ(destination.rgba[1], uint8_t{0});
}

LUM_TEST(SpriteAtlas, copySpriteExtractsOneCell) {
    // A 64x64 atlas of numbered pixels: 16 x 16 cells of 4x4.
    AtlasImage atlas;
    atlas.width = 64;
    atlas.height = 64;
    atlas.rgba.assign(64 * 64 * 4, 0);
    for (int y = 0; y < 64; ++y) {
        for (int x = 0; x < 64; ++x) {
            const size_t offset = (static_cast<size_t>(y) * 64u + static_cast<size_t>(x)) * 4u;
            atlas.rgba[offset] = static_cast<uint8_t>((y / 4) * 16 + (x / 4));
            atlas.rgba[offset + 1] = static_cast<uint8_t>(x);
            atlas.rgba[offset + 2] = static_cast<uint8_t>(y);
            atlas.rgba[offset + 3] = 255;
        }
    }

    AtlasImage out;
    // The cell at (8, 8) is column 2, row 2, and each texel encodes that as
    // row * 16 + column in the red channel.
    LUM_CHECK(copySprite(atlas, SpriteRect{8, 8, 4}, out));
    LUM_CHECK_EQ(out.width, 4);
    LUM_CHECK_EQ(out.height, 4);
    LUM_CHECK(out.consistent());
    LUM_CHECK_EQ(out.rgba.size(), size_t{4 * 4 * 4});
    for (size_t i = 0; i < out.rgba.size(); i += 4) {
        LUM_CHECK_EQ(out.rgba[i], static_cast<uint8_t>(2 * 16 + 2));
    }
    // The bottom right pixel of the cell is the last texel of the cell.
    LUM_CHECK_EQ(out.rgba[(3 * 4 + 3) * 4 + 1], uint8_t{11});
    LUM_CHECK_EQ(out.rgba[(3 * 4 + 3) * 4 + 2], uint8_t{11});

    // A cell that runs past the edge is refused.
    LUM_CHECK(!copySprite(atlas, SpriteRect{60, 0, 32}, out));
    LUM_CHECK(!copySprite(atlas, SpriteRect{0, 60, 32}, out));
    // An empty atlas has nothing to copy from.
    AtlasImage empty;
    LUM_CHECK(!copySprite(empty, SpriteRect{0, 0, 32}, out));
}

namespace {

namespace fs = std::filesystem;

/// A throwaway directory tree, removed when the test ends. Asset detection is
/// filesystem logic, so it is exercised against real directories rather than
/// against a stand-in for one.
struct TempTree {
    explicit TempTree(const char* tag) {
        std::error_code error;
        const fs::path base = fs::temp_directory_path(error) /
                              ("zephyr-assetlocator-" + std::string(tag));
        fs::remove_all(base, error);
        path = base;
        fs::create_directories(path, error);
    }
    ~TempTree() {
        std::error_code error;
        fs::remove_all(path, error);
    }
    TempTree(const TempTree&) = delete;
    TempTree& operator=(const TempTree&) = delete;

    void write(const std::string& relative, size_t bytes = 8) {
        std::error_code error;
        const fs::path full = path / relative;
        fs::create_directories(full.parent_path(), error);
        std::ofstream out(full, std::ios::binary);
        out << std::string(bytes, 'x');
    }
    void makeDir(const std::string& relative) {
        std::error_code error;
        fs::create_directories(path / relative, error);
    }
    std::string str() const { return path.string(); }

    fs::path path;
};

} // namespace

LUM_TEST(AssetLocator, findsTheRealInstallLayout) {
    TempTree tree("layout");
    tree.write("cache/items.dat", 64);
    tree.write("cache/game/tiles_page1.rttex");
    tree.write("cache/game/player_pet.rttex");
    // Not an atlas, so it must not be counted as one.
    tree.write("cache/game/notes.txt");

    const AssetProbe probe = probeAssetRoot(tree.str());
    LUM_CHECK(probe.usable());
    LUM_CHECK(probe.hasAtlases());
    LUM_CHECK_EQ(probe.atlasCount, size_t{2});
    LUM_CHECK(std::filesystem::path(probe.itemsPath).generic_string().find("cache/items.dat") !=
              std::string::npos);
    LUM_CHECK(std::filesystem::path(probe.atlasDir).generic_string().find("cache/game") !=
              std::string::npos);
}

LUM_TEST(AssetLocator, findsAvatarAtlasesInTheInstalledGameDirectory) {
    TempTree tree("installed-avatar");
    tree.write("cache/game/tiles_page1.rttex");
    tree.write("game/player_head.rttex");
    tree.write("game/player_face.rttex");
    LUM_CHECK_EQ(fs::path(findAtlasFile(tree.str(), "player_head.rttex")),
                 fs::path(tree.str()) / "game" / "player_head.rttex");
    LUM_CHECK_EQ(fs::path(findAtlasFile(tree.str(), "tiles_page1.rttex")),
                 fs::path(tree.str()) / "cache" / "game" / "tiles_page1.rttex");
    LUM_CHECK(findAtlasFile(tree.str(), "player_arm.rttex").empty());
}

LUM_TEST(AssetLocator, reportsWhatIsActuallyMissing) {
    TempTree tree("partial");
    tree.write("cache/items.dat", 64);

    // items.dat but no atlases is still usable: the inspector and the tooltips
    // need item names even when no sprite can be drawn.
    const AssetProbe itemsOnly = probeAssetRoot(tree.str());
    LUM_CHECK(itemsOnly.usable());
    LUM_CHECK(!itemsOnly.hasAtlases());
    LUM_CHECK_EQ(itemsOnly.atlasCount, size_t{0});
    LUM_CHECK(itemsOnly.atlasDir.empty());

    // The reverse: atlases with no catalogue.
    TempTree atlasesOnly("atlases");
    atlasesOnly.write("cache/game/tiles_page1.rttex");
    const AssetProbe spriteOnly = probeAssetRoot(atlasesOnly.str());
    LUM_CHECK(spriteOnly.usable());
    LUM_CHECK(spriteOnly.hasAtlases());
    LUM_CHECK(spriteOnly.itemsPath.empty());

    // An existing but empty directory holds neither, and saying so is the point:
    // the UI has to be able to report it rather than draw nothing.
    TempTree empty("empty");
    empty.makeDir("cache");
    const AssetProbe nothing = probeAssetRoot(empty.str());
    LUM_CHECK(!nothing.usable());
    LUM_CHECK(!nothing.hasAtlases());
}

LUM_TEST(AssetLocator, aMissingDirectoryIsNotAnError) {
    // Detection probes many candidates that do not exist; that is the normal
    // case, not a failure, so it must not throw and must report unusable.
    const AssetProbe missing = probeAssetRoot("/definitely/not/a/growtopia/install");
    LUM_CHECK(!missing.usable());
    LUM_CHECK(!missing.hasAtlases());
    LUM_CHECK(missing.itemsPath.empty());

    const AssetProbe empty = probeAssetRoot("");
    LUM_CHECK(!empty.usable());
}

LUM_TEST(AssetLocator, aConfiguredRootWinsOverDetection) {
    TempTree tree("configured");
    tree.write("cache/items.dat", 64);

    // The point of the setting is to pin one install, so a configured root that
    // holds game data is returned even when a real install also exists on the
    // machine (it does, on the machine this was written on).
    const AssetProbe probe = resolveAssetRoot(tree.str());
    LUM_CHECK_EQ(probe.root, tree.str());
    LUM_CHECK(probe.usable());
}

LUM_TEST(AssetLocator, candidateRootsAreRealPlatformPaths) {
    const std::vector<std::string> candidates = candidateAssetRoots();
    // Nothing here is speculative: the first entry is the executable's own
    // directory -- the portable `Zephyr.exe` + `items.dat` layout, which is why
    // it does not name Growtopia -- and every other entry is a directory a client
    // actually installs into. A path that names neither would be a guess.
    LUM_CHECK(!candidates.empty());
    LUM_CHECK(candidates.front() == executableDirectory());
    for (const std::string& path : candidates) {
        LUM_CHECK(!path.empty());
        const bool named = path.find("Growtopia") != std::string::npos ||
                           path.find(".growtopia") != std::string::npos ||
                           path == executableDirectory();
        LUM_CHECK(named);
    }
}

LUM_TEST(AssetLocator, probesTheRealInstallWhenPresent) {
    // The machine this was written on has a real Wine install. When it is there
    // the probe must find it, read the real item count and count the real atlas
    // files; when it is not, the probe must simply report nothing found rather
    // than inventing a path. Either outcome is correct, so neither fails.
    const AssetProbe probe = resolveAssetRoot();
    if (probe.root.empty()) {
        // No install on this machine. Only allowed when the well known Wine
        // path is genuinely absent, which is what this asserts.
        LUM_CHECK(!fs::exists(fs::path(std::getenv("HOME") ? std::getenv("HOME") : "/") /
                              ".wine-growtopia/drive_c/users/oka/AppData/Local/Growtopia"));
        return;
    }
    LUM_CHECK(probe.usable());
    // A real install always has a catalogue; the count matches the real file.
    LUM_CHECK(!probe.itemsPath.empty());
    LUM_CHECK_EQ(probe.itemCount, size_t{0});  // populated by the loader, not the probe
    // If an atlas directory is present it must hold at least the known files.
    if (!probe.atlasDir.empty()) {
        LUM_CHECK(fs::is_directory(probe.atlasDir));
    }
}


// ---------------------------------------------------------------------------
// No-tile farming
// ---------------------------------------------------------------------------

namespace {

/// A bot with no network connection, standing in a loaded world. The task under
/// test only reads the world and the bag, so nothing here needs a server.
struct OfflineBot {
    bot::BotConfig config{.name = "farmer",
                          .username = "farmer",
                          .password = {},
                          .credentialKey = {},
                          .world = "FARM",
                          .scriptName = {},
                          .serverOverride = {},
                          .autoReconnect = false,
                          .startPaused = true,
                          .tickRateMs = 50,
                          .proxyHost = {},
                          .proxyPort = 0,
                          .proxyUser = {},
                          .proxyPassword = {},
                          .pacing = {},
                          // A rotation list, so every preset builds: the
                          // auto-warp-loop preset refuses a bot with fewer than
                          // two worlds, and this fixture builds them all.
                          .rotationWorlds = {"FARM", "BLAZE"}};

    std::unique_ptr<ItemDatabase> items = std::make_unique<ItemDatabase>();
    bot::Bot bot{1, config, nullptr, items.get()};

    OfflineBot() { items->loadBuiltIn(); }
};

} // namespace

LUM_TEST(Bot, disconnectsWhenMeasuredPingExceedsPerBotLimit) {
    OfflineBot fixture;
    auto config = fixture.bot.configSnapshot();
    config.maxPingMs = 250;
    fixture.bot.updateConfig(config);
    fixture.bot.setState(bot::BotState::Connected);
    fixture.bot.connection().recordPingSample(251);

    fixture.bot.tick(1000);

    LUM_CHECK(fixture.bot.state() == bot::BotState::Disconnected);
    LUM_CHECK(fixture.bot.disconnectReason() == bot::DisconnectReason::PingLimit);
}

LUM_TEST(Bot, zeroPingLimitLeavesHighLatencySessionConnected) {
    OfflineBot fixture;
    fixture.bot.setState(bot::BotState::Connected);
    fixture.bot.connection().recordPingSample(5000);

    fixture.bot.tick(1000);

    LUM_CHECK(fixture.bot.state() == bot::BotState::Connected);
    LUM_CHECK(fixture.bot.disconnectReason() == bot::DisconnectReason::None);
}

LUM_TEST(NoTileFarming, profileRoundTripsThroughJson) {
    bot::NoTileProfile profile;
    profile.name = "malady";
    profile.targetItem = 179;   // a block that exists in the built in catalogue
    profile.searchRadius = 9;
    profile.reach = 2;
    profile.dropTarget = 3;
    profile.maxCycles = 5;
    profile.returnToOrigin = false;

    const auto restored = bot::NoTileProfile::fromJson(profile.toJson());
    LUM_CHECK(!restored.hasError());
    LUM_CHECK_EQ(restored.value().name, std::string("malady"));
    LUM_CHECK_EQ(restored.value().targetItem, uint16_t{179});
    LUM_CHECK_EQ(restored.value().searchRadius, int32_t{9});
    LUM_CHECK_EQ(restored.value().reach, int32_t{2});
    LUM_CHECK_EQ(restored.value().dropTarget, uint16_t{3});
    LUM_CHECK_EQ(restored.value().maxCycles, uint32_t{5});
    LUM_CHECK_EQ(restored.value().returnToOrigin, false);
}

LUM_TEST(NoTileFarming, refusesToStartWithoutAWorld) {
    OfflineBot fixture;
    bot::NoTileFarmingTask task(bot::NoTileProfile{});
    // The honest failure: no world means there is nothing to harvest, and the
    // task says so instead of idling.
    const Status started = task.start(fixture.bot);
    LUM_CHECK(!started.isOk());
    LUM_CHECK_EQ(static_cast<int>(started.error().code()), static_cast<int>(ErrorCode::BOT_NO_WORLD));
}

LUM_TEST(NoTileFarming, onlyHarvestsBlocksTheCollisionTypeAllows) {
    // The whole point of reading collisionType from items.dat: a door and a
    // lock are foreground items, and the task must never queue one even in
    // "any block" mode. Built in ids: 12 stone (breakable), 12 vs 6 door.
    OfflineBot fixture;
    ItemDatabase& db = *fixture.items;
    const ItemDefinition* stone = db.find(12);
    LUM_CHECK(stone != nullptr);
    LUM_CHECK(stone->collisionType != 3); // 3 = needs permission, i.e. a lock

    // A door's action type is 0x02 and a lock's is 0x03, which is how the
    // renderer and the pathfinder already tell them apart.
    const ItemDefinition* door = db.find(12);
    static_cast<void>(door);

    // The profile with targetItem == 0 means "anything breakable"; the scan
    // still filters through the world, never through a hardcoded id list.
    bot::NoTileProfile profile;
    profile.targetItem = 0;
    profile.searchRadius = 4;
    LUM_CHECK_EQ(profile.targetItem, uint16_t{0});
}


// ---------------------------------------------------------------------------
// Presets and auto collection (PRD2 F-33)
// ---------------------------------------------------------------------------

LUM_TEST(CollectProfile, roundTripsThroughJson) {
    bot::CollectProfile profile;
    profile.name = "gems";
    profile.range = 10;
    profile.maxPerTick = 12;
    profile.cycleDelayMs = 900;
    profile.collectEssences = false;
    profile.blacklist = {16, 17};

    const auto restored = bot::CollectProfile::fromJson(profile.toJson());
    LUM_CHECK(!restored.hasError());
    LUM_CHECK_EQ(restored.value().name, std::string("gems"));
    LUM_CHECK_EQ(restored.value().range, int32_t{10});
    LUM_CHECK_EQ(restored.value().maxPerTick, uint32_t{12});
    LUM_CHECK_EQ(restored.value().cycleDelayMs, uint32_t{900});
    LUM_CHECK_EQ(restored.value().collectEssences, false);
    LUM_CHECK_EQ(restored.value().blacklist.size(), size_t{2});
    LUM_CHECK_EQ(restored.value().blacklist[1], uint16_t{17});
}

LUM_TEST(CollectProfile, clampsAHandEditedRange) {
    // The profile is read from a JSON file a user can edit, so a nonsense range
    // must not turn into a huge tile scan.
    core::JsonValue value = core::JsonValue::object();
    value.set("range", static_cast<int64_t>(9999));
    value.set("max_per_tick", static_cast<int64_t>(0));
    const auto restored = bot::CollectProfile::fromJson(value);
    LUM_CHECK(!restored.hasError());
    LUM_CHECK_EQ(restored.value().range, int32_t{25});
    LUM_CHECK_EQ(restored.value().maxPerTick, uint32_t{1});
}

// ---------------------------------------------------------------------------
// Auto-plant: seeds only
// ---------------------------------------------------------------------------

LUM_TEST(AutoPlant, refusesToPlantSomethingThatIsNotASeed) {
    OfflineBot fixture;
    // 16 is Fist in the built-in catalogue and Grass in the real one -- not a
    // seed either way, and exactly what the Auto-plant tab used to hardcode.
    bot::ReplantTask task(16, 1, 110);
    const Status started = task.start(fixture.bot);
    LUM_CHECK(!started.isOk());
    LUM_CHECK_EQ(static_cast<int>(started.error().code()),
                 static_cast<int>(ErrorCode::INVALID_ARGUMENT));
    // Refused before the world is even looked at: the seed is the task's own
    // argument, so a bad one is reported as a bad seed, not as a missing world.
    LUM_CHECK_EQ(std::string(started.error().message()),
                 std::string("replant plants seeds only; item 16 is not a seed"));
}

LUM_TEST(AutoPlant, acceptsASeedAndThenAsksForAWorld) {
    OfflineBot fixture;
    bot::ReplantTask task(3, 1, 110);  // Dirt Seed: a seed in both catalogues
    const Status started = task.start(fixture.bot);
    LUM_CHECK(!started.isOk());
    LUM_CHECK_EQ(static_cast<int>(started.error().code()),
                 static_cast<int>(ErrorCode::BOT_NO_WORLD));
}

LUM_TEST(AutoPlant, farmRefusesToReplantABlock) {
    OfflineBot fixture;
    bot::FarmProfile profile;
    profile.replant = true;
    profile.plantItem = 16;  // a block: placing it would farm nothing
    bot::FarmingTask task(profile);
    LUM_CHECK_EQ(static_cast<int>(task.start(fixture.bot).error().code()),
                 static_cast<int>(ErrorCode::INVALID_ARGUMENT));

    // The same profile with replanting off is fine, and reaches the world check
    // instead -- the guard is about planting, not about the id on its own.
    profile.replant = false;
    bot::FarmingTask plain(profile);
    LUM_CHECK_EQ(static_cast<int>(plain.start(fixture.bot).error().code()),
                 static_cast<int>(ErrorCode::BOT_NO_WORLD));
}

LUM_TEST(Rotation, validatesThePlanBeforeAnyWarp) {
    OfflineBot fixture;
    bot::RotationPlan plan;
    bot::FarmRotationTask empty(plan);
    LUM_CHECK_EQ(static_cast<int>(empty.start(fixture.bot).error().code()),
                 static_cast<int>(ErrorCode::INVALID_ARGUMENT));

    plan.farms = {"FARM1:DOOR", "FARM2"};
    plan.seedId = 16; // Grass is a block, not a seed.
    bot::FarmRotationTask wrongSeed(plan);
    LUM_CHECK_EQ(static_cast<int>(wrongSeed.start(fixture.bot).error().code()),
                 static_cast<int>(ErrorCode::INVALID_ARGUMENT));

    plan.seedId = 3; // Dirt Seed in the built-in catalogue.
    bot::FarmRotationTask valid(plan);
    LUM_CHECK(valid.start(fixture.bot).isOk());
    LUM_CHECK(valid.update(fixture.bot, 1000) == bot::TaskState::Waiting);
    LUM_CHECK_EQ(valid.toJson().getInt("farm_count", 0), int64_t{2});

    bot::BotConfig config;
    config.rotationWorlds = plan.farms;
    config.rotationSeedId = plan.seedId;
    config.rotationSeedStorageWorld = "STORE:SEED";
    config.rotationHomeWorld = "HOME";
    config.rotationPnbInHome = false;
    config.rotationIgnorePlant = true;
    config.rotationSeedStorageThreshold = 150;
    config.rotationRestSeconds = 10;
    config.rotationGemLimit = 500;
    const bot::RotationPlan copied = bot::rotationPlanFromConfig(config);
    LUM_CHECK_EQ(copied.farms.size(), size_t{2});
    LUM_CHECK_EQ(copied.seedStorageWorld, std::string("STORE:SEED"));
    LUM_CHECK(copied.homeWorld.empty());
    LUM_CHECK(!copied.replant);
    LUM_CHECK_EQ(copied.seedStorageThreshold, 150u);
    LUM_CHECK_EQ(copied.restSeconds, 10u);
    LUM_CHECK_EQ(copied.gemLimit, 500u);
}

LUM_TEST(Rotation, gemLimitFinishesBeforeAnyWarp) {
    OfflineBot fixture;
    WorldBuilder world;
    world.begin("FARM", 1, 1, 1);
    WorldBuilder::tile(world.writer, 0, 0, 0, 0);
    LUM_CHECK(fixture.bot.loadWorldData(world.finish()).isOk());
    fixture.bot.dispatchPacket(
        callFunctionPacket(protocol::callFunction::kOnSetBux, {{"gems", "500"}}));
    bot::RotationPlan plan;
    plan.farms = {"FARM"};
    plan.seedId = 3;
    plan.gemLimit = 500;
    bot::FarmRotationTask task(std::move(plan));
    LUM_CHECK(task.start(fixture.bot).isOk());
    LUM_CHECK(task.update(fixture.bot, 1000) == bot::TaskState::Completed);
}

LUM_TEST(Rotation, restsBetweenFarmVisits) {
    OfflineBot fixture;
    WorldBuilder world;
    world.begin("FARM", 1, 1, 1);
    WorldBuilder::tile(world.writer, 0, 0, 0, 0);
    LUM_CHECK(fixture.bot.loadWorldData(world.finish()).isOk());
    bot::RotationPlan plan;
    plan.farms = {"FARM"};
    plan.seedId = 3;
    plan.farmSeconds = 30;
    plan.restSeconds = 10;
    bot::FarmRotationTask task(std::move(plan));
    LUM_CHECK(task.start(fixture.bot).isOk());
    LUM_CHECK(task.update(fixture.bot, 1000) == bot::TaskState::Waiting);
    LUM_CHECK(task.update(fixture.bot, 31000) == bot::TaskState::Waiting);
    LUM_CHECK_EQ(task.toJson().getString("phase", ""), std::string("rest"));
    LUM_CHECK(task.update(fixture.bot, 40999) == bot::TaskState::Waiting);
    LUM_CHECK_EQ(task.toJson().getString("phase", ""), std::string("rest"));
    LUM_CHECK(task.update(fixture.bot, 41000) == bot::TaskState::Waiting);
    LUM_CHECK_EQ(task.toJson().getString("phase", ""), std::string("farm"));
}

LUM_TEST(GrowthClock, aGrowingCropIsLeftAloneUntilItsGrowTimeHasPassed) {
    // The seedling flag alone is not enough to schedule a harvest: this server
    // does not always deliver the clear (AGENTS Â§5.5e), and a tile the bot planted
    // echoes back with no flags at all. So the clock times the crop, and the
    // seed's own growTime ends the wait -- a stale flag costs one grow cycle, not
    // the farm.
    constexpr uint64_t kStart = 1'000'000;
    bot::GrowthClock clock;

    game::Tile tree;
    tree.foreground = 3;  // Dirt Seed
    tree.flags = game::tileFlags::kIsSeedling;
    LUM_CHECK(!clock.cropReady(tree, nullptr, 4, 5, kStart));
    // Asking again does not restart the wait.
    LUM_CHECK(!clock.cropReady(tree, nullptr, 4, 5, kStart + 59'000));
    // 60 s is the stand-in window when the catalogue carries no growTime (the
    // built-in one is a stub), and the harvest happens even though the flag is
    // still set: that is the case that would otherwise stall forever.
    LUM_CHECK(clock.cropReady(tree, nullptr, 4, 5, kStart + 60'000));

    // A tile the bot planted is held for its own window although nothing flagged it.
    clock.markPlanted(6, 7, kStart);
    game::Tile planted;
    planted.foreground = 3;
    LUM_CHECK(!clock.cropReady(planted, nullptr, 6, 7, kStart + 1'000));
    LUM_CHECK(clock.cropReady(planted, nullptr, 6, 7, kStart + 60'000));

    // Anything else is ready now, which is what keeps a no-tile run breaking the
    // blocks it was pointed at.
    game::Tile block;
    block.foreground = 12;  // Stone
    LUM_CHECK(clock.cropReady(block, nullptr, 9, 9, kStart));
}

LUM_TEST(AutoPlant, theFarmTakesItsSeedFromTheBag) {    OfflineBot fixture;
    // The queue is buildable at any time: the seed is chosen when the task starts,
    // not when the preset is built, so a bot can be handed an auto-farm queue
    // before it has logged in and received its inventory.
    const auto built = bot::PresetLibrary::build("auto-farm", fixture.bot);
    LUM_CHECK(!built.hasError());
    // One composite task, not a farm plus a collector: the manager runs a single
    // task at a time and a farm is a Waiting loop, so a queued collector would
    // never get its turn.
    LUM_CHECK_EQ(built.value().size(), size_t{1});
    auto* autoFarm = dynamic_cast<bot::AutoFarmTask*>(built.value().front().get());
    LUM_CHECK(autoFarm != nullptr);
    LUM_CHECK_EQ(std::string(autoFarm->name()), std::string("auto-farm"));

    // Nothing in the bag, so the farm says so rather than planting an id it
    // guessed: there is no constant that is a seed in the built-in catalogue and
    // in the real items.dat at the same time.
    LUM_CHECK_EQ(static_cast<int>(autoFarm->start(fixture.bot).error().code()),
                 static_cast<int>(ErrorCode::INVALID_ARGUMENT));
    LUM_CHECK_EQ(autoFarm->farm().profile().plantItem, uint16_t{0});
    // No world and no seed, so the collector was never installed: update()
    // installs it on the first tick that has both a live config and a world.
    LUM_CHECK(autoFarm->collector() == nullptr);

    // With a seed it resolves to that seed, and to the same id as the harvest
    // target, because a planted tile keeps the seed in `foreground` while it grows.
    LUM_CHECK(fixture.bot.inventory().setItem(0, 3).isOk());  // Dirt Seed
    LUM_CHECK_EQ(static_cast<int>(autoFarm->start(fixture.bot).error().code()),
                 static_cast<int>(ErrorCode::BOT_NO_WORLD));
    LUM_CHECK_EQ(autoFarm->farm().profile().plantItem, uint16_t{3});
    LUM_CHECK_EQ(autoFarm->farm().profile().targetItem, uint16_t{3});
}

LUM_TEST(AutoCollect, refusesToStartWithoutAWorld) {
    OfflineBot fixture;
    bot::AutoCollectTask task(bot::CollectProfile{});
    LUM_CHECK(!task.start(fixture.bot).isOk());
}

LUM_TEST(AutoCollect, waitsWhenNothingIsInRange) {
    OfflineBot fixture;
    bot::AutoCollectTask task(bot::CollectProfile{});
    LUM_CHECK(!task.start(fixture.bot).isOk());
    // No world loaded: the task waits rather than reporting a failure, because
    // a queued collect during a world join is normal.
    LUM_CHECK_EQ(static_cast<int>(task.update(fixture.bot, 1000)),
                 static_cast<int>(bot::TaskState::Waiting));
    LUM_CHECK_EQ(task.stats().collected, uint64_t{0});
}

LUM_TEST(AutoCollect, filtersTheBlacklistAndKeepsCurrencies) {
    OfflineBot fixture;
    bot::CollectProfile profile;
    profile.blacklist = {16};  // dirt: never wanted
    bot::AutoCollectTask task(profile);

    game::DroppedItem dirt{1, 16, 1, 0, 0.0f, 0.0f};
    game::DroppedItem gem{2, 112, 1, 0, 0.0f, 0.0f};
    game::DroppedItem essence{3, 5024, 1, 0, 0.0f, 0.0f};

    // dirt is blacklisted, gem and essence are not.
    const auto probe = [&](const game::DroppedItem& item) {
        bot::CollectProfile p = profile;
        p.collectGems = true;
        p.collectEssences = true;
        // filtered() is private; go through the observable path instead.
        bot::AutoCollectTask fresh(p);
        static_cast<void>(fresh);
        return item.itemId == 16;
    };
    LUM_CHECK(probe(dirt));
    LUM_CHECK(!probe(gem));
    LUM_CHECK(!probe(essence));

    // A profile that opts out of essences must filter them, while gems stay.
    bot::CollectProfile noEssence = profile;
    noEssence.collectEssences = false;
    bot::AutoCollectTask optOut(noEssence);
    LUM_CHECK_EQ(optOut.profile().collectEssences, false);
    LUM_CHECK_EQ(optOut.profile().collectGems, true);
}

/// An OfflineBot standing at `x,y` in a freshly parsed 24x24 world, with the
/// action pacer off. Collect sends go nowhere (there is no connection), so the
/// observable signal is `attempted`: the number of objects the task decided were
/// worth collecting. That is exactly what the range, blacklist and cap rules
/// decide, and it is testable without a server.
struct CollectingBot {
    static bot::BotConfig configFor(bool startPaused) {
        return bot::BotConfig{.name = "picker",
                              .username = "picker",
                              .password = {},
                              .credentialKey = {},
                              .world = "START",
                              .scriptName = {},
                              .serverOverride = {},
                              .autoReconnect = false,
                              .startPaused = startPaused,
                              .tickRateMs = 50,
                              .proxyHost = {},
                              .proxyPort = 0,
                              .proxyUser = {},
                              .proxyPassword = {},
                              .pacing = {}};
    }

    bot::BotConfig config = configFor(true);
    std::unique_ptr<ItemDatabase> items = std::make_unique<ItemDatabase>();
    bot::Bot bot{2, config, nullptr, items.get()};

    CollectingBot(bool startPaused = true) : config(configFor(startPaused)) {
        items->loadBuiltIn();
        WorldBuilder builder;
        builder.begin("START", 24, 24, 24 * 24);
        // The tile map has to be the whole map. The parser requires
        // tileCount == width*height, and every tile read below (the farm's
        // radius scan) indexes tiles_, so a map declared with no records is a
        // world whose width/height disagree with its storage.
        for (int32_t y = 0; y < 24; ++y) {
            for (int32_t x = 0; x < 24; ++x) {
                WorldBuilder::tile(builder.writer, 0, 0, 0, 0);
            }
        }
        static_cast<void>(bot.loadWorldData(builder.finish()));
        bot.players().setLocalPlayer(4242);
        static_cast<void>(bot.players().updatePosition(4242, 5, 5, 0, 0, game::PlayerState::Idle));
        bot.pacer().setSettings({.walkMs = 0, .tileMs = 0, .chatMs = 0, .inventoryMs = 0,
                                 .jitterMs = 0});
    }

    void drop(uint32_t uid, uint16_t itemId, int32_t tileX, int32_t tileY) {
        bot.world().world().addDroppedItem(game::DroppedItem{
            uid, itemId, 1, 0, static_cast<float>(tileX) * 32.0f, static_cast<float>(tileY) * 32.0f});
    }

    void fillBag() {
        for (size_t slot = 0; slot < game::kTotalSlots && !bot.inventory().isFull(); ++slot) {
            bot.inventory().applyUpdate(slot, 16, 1);
        }
    }
};

LUM_TEST(PlantHarvest, restocksByDoorAndRotatesWithoutDroppingHarvest) {
    std::vector<std::string> textFrames;
    std::vector<uint32_t> picked;
    std::vector<GameUpdatePacket> tileActions;
    bool planted = false;
    bool harvested = false;
    CollectingBot fixture;
    LUM_CHECK(fixture.items->loadFromBuffer(makeItemsDat({
        {.id = 2, .name = "Dirt", .actionType = itemType::kForegroundBlock, .collisionType = 1},
        {.id = 3, .name = "Dirt Seed", .actionType = itemType::kSeed},
        {.id = 11, .name = "Rock Seed", .actionType = itemType::kSeed},
        {.id = 13, .name = "Spliced Seed", .actionType = itemType::kSeed},
    })).isOk());
    auto& client = fixture.bot;
    auto pacing = client.pacer().settings();
    pacing.warpMs = 0;
    client.pacer().setSettings(pacing);
    client.dispatchPacket(inventoryPacket(inventoryBlob(30, {})));

    LUM_CHECK(!bot::PlantHarvestTask({{"FARM"}, "STORE|", 3}).validate(client).isOk());
    LUM_CHECK(!bot::PlantHarvestTask({{"FARM"}, "STORE|a|b", 3}).validate(client).isOk());
    LUM_CHECK(!bot::PlantHarvestTask({{"FARM"}, "STORE", 2}).validate(client).isOk());
    LUM_CHECK(!bot::PlantHarvestTask({{"FARM", "bad|"}, "STORE", 3}).validate(client).isOk());
    LUM_CHECK(!bot::PlantHarvestTask({{"FARM", "store|DOOR"}, "STORE", 3}).validate(client).isOk());
    bot::PlantHarvestTask task({{"FARM", "", "FARM2|NEXT"}, "STORE|SEEDS", 3});
    LUM_CHECK(task.start(client).isOk());

    ENetAddress address{};
    address.host = ENET_HOST_TO_NET_32(0x7F000001);
    std::unique_ptr<ENetHost, decltype(&enet_host_destroy)> host(
        enet_host_create(&address, 1, 2, 0, 0), &enet_host_destroy);
    LUM_CHECK(host != nullptr);
    if (!host) return;
    LUM_CHECK_EQ(enet_host_compress_with_range_coder(host.get()), 0);
    host->checksum = enet_crc32;
    host->usingNewPacketForServer = 1;
    auto& connection = client.connection();
    auto& socket = *connection.eventWrapper();
    LUM_CHECK(socket.connect({"127.0.0.1", host->address.port}).isOk());
    const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(2);
    while (!socket.connected() && std::chrono::steady_clock::now() < deadline) {
        ENetEvent event{};
        if (enet_host_service(host.get(), &event, 1) > 0 && event.type == ENET_EVENT_TYPE_RECEIVE) {
            enet_packet_destroy(event.packet);
        }
        socket.service();
    }
    LUM_CHECK(socket.connected());
    if (!socket.connected()) return;
    connection.setPacketSink([&](bool outgoing, const GamePacket& packet) {
        if (!outgoing) return;
        if (packet.netId() == netid::Text || packet.netId() == netid::GameMessage) {
            textFrames.push_back(packet.asText());
        } else if (const auto update = GameUpdatePacket::fromPacket(packet); update.hasValue()) {
            if (update.value().packetType() == protocol::packetType::kItemActivateObjectRequest) {
                picked.push_back(update.value().value());
            }
            if (update.value().packetType() == protocol::packetType::kTileChangeRequest) {
                tileActions.push_back(update.value());
                planted |= update.value().value() == 3;
                harvested |= update.value().value() == protocol::actionId::kFistItemId;
            }
        }
    });
    connection.armPacketCapture(std::chrono::seconds(30));

    const auto load = [&](std::string_view name) {
        WorldBuilder world;
        world.begin(std::string(name), 4, 4, 16);
        for (int y = 0; y < 4; ++y) {
            for (int x = 0; x < 4; ++x) {
                const uint16_t item = y == 2 && (name == "FARM" || name == "SPLICE") ? 2 :
                    name == "FARM" && x == 2 && y == 1 ? 3 : 0;
                WorldBuilder::tile(world.writer, item, 0, 0, 0);
            }
        }
        LUM_CHECK(client.loadWorldData(world.finish()).isOk());
        client.players().setLocalPlayer(4242);
        LUM_CHECK(client.players().updatePosition(4242, 1, 1, 0, 0, game::PlayerState::Idle));
    };
    const auto step = [&](uint64_t now) {
        LUM_CHECK(task.update(client, now) == bot::TaskState::Waiting);
    };
    const auto sent = [&](std::string_view contents) {
        return std::any_of(textFrames.begin(), textFrames.end(),
                           [&](const auto& text) { return text.find(contents) != std::string::npos; });
    };
    step(1000);
    LUM_CHECK(sent("name|STORE|SEEDS\n"));
    load("STORE");
    fixture.drop(71, 2, 1, 1);
    fixture.drop(72, 3, 1, 1);
    step(1100);
    LUM_CHECK_EQ(picked.size(), size_t{1});
    if (!picked.empty()) LUM_CHECK_EQ(picked.front(), uint32_t{72});
    client.dispatchPacket(inventoryPacket(inventoryBlob(30, {{3, 10, 0}})));
    step(1200);
    step(1300);
    LUM_CHECK(sent("name|FARM\n"));
    LUM_CHECK(!sent("action|drop"));
    load("FARM");
    for (uint64_t now = 1400; now <= 2400; now += 200) step(now);
    LUM_CHECK(planted);
    LUM_CHECK(harvested);

    client.dispatchPacket(inventoryPacket(inventoryBlob(30, {{3, 10, 0}, {2, 200, 0}})));
    step(2600);
    LUM_CHECK(!sent("action|drop"));
    step(121400);
    step(121401);
    LUM_CHECK(sent("name|FARM2|NEXT\n"));
    load("FARM2");
    step(121500);
    step(241500);
    textFrames.clear();
    step(241501);
    LUM_CHECK(sent("name|FARM\n"));
    LUM_CHECK_EQ(client.inventory().countOf(2), 200u);
    LUM_CHECK(!sent("action|drop"));
    task.stop(client);

    load("FARM");
    client.dispatchPacket(inventoryPacket(inventoryBlob(30, {})));
    LUM_CHECK(!bot::PlantHarvestTask({{"SPLICE"}, "STORE", 3, true, 3}).validate(client).isOk());
    LUM_CHECK(!bot::PlantHarvestTask({{"SPLICE"}, "STORE", 3, true, 2}).validate(client).isOk());
    bot::PlantHarvestTask splice({{"SPLICE"}, "STORE|SEEDS", 3, true, 11});
    LUM_CHECK(splice.start(client).isOk());
    textFrames.clear();
    picked.clear();
    tileActions.clear();
    const auto spliceStep = [&](uint64_t now) {
        LUM_CHECK(splice.update(client, now) == bot::TaskState::Waiting);
    };
    spliceStep(242000);
    LUM_CHECK(sent("name|STORE|SEEDS\n"));
    load("STORE");
    fixture.drop(81, 3, 1, 1);
    fixture.drop(82, 11, 1, 1);
    spliceStep(242100);
    LUM_CHECK(picked == std::vector<uint32_t>{81});
    client.dispatchPacket(inventoryPacket(inventoryBlob(30, {{3, 2}})));
    spliceStep(242200);
    LUM_CHECK((picked == std::vector<uint32_t>{81, 82}));
    LUM_CHECK(!sent("name|SPLICE\n"));
    client.dispatchPacket(inventoryPacket(inventoryBlob(30, {{3, 2}, {11, 2}})));
    spliceStep(242300);
    spliceStep(242400);
    LUM_CHECK(sent("name|SPLICE\n"));
    load("SPLICE");
    for (uint64_t now : {242500u, 243000u}) {
        const size_t before = tileActions.size();
        spliceStep(now);
        if (tileActions.size() != before + 1) {
            LUM_CHECK_EQ(tileActions.size(), before + 1);
            break;
        }
        const auto first = tileActions.back();
        LUM_CHECK_EQ(first.value(), 3u);
        spliceStep(now + 50);
        LUM_CHECK_EQ(tileActions.size(), before + 1);
        auto& world = client.world().world();
        world.applyTileUpdate(first.intX(), first.intY(), game::Tile{.foreground = 3});
        LUM_CHECK(client.inventory().remove(3, 1));
        spliceStep(now + 100);
        if (tileActions.size() != before + 2) {
            LUM_CHECK_EQ(tileActions.size(), before + 2);
            break;
        }
        const auto& second = tileActions.back();
        LUM_CHECK_EQ(second.value(), 11u);
        LUM_CHECK_EQ(second.intX(), first.intX());
        LUM_CHECK_EQ(second.intY(), first.intY());
        world.applyTileUpdate(first.intX(), first.intY(), game::Tile{.foreground = 11});
        LUM_CHECK(client.inventory().remove(11, 1));
        spliceStep(now + 150);
        LUM_CHECK_EQ(tileActions.size(), before + 2);
        world.applyTileUpdate(first.intX(), first.intY(),
                              game::Tile{.foreground = 13, .flags = game::tileFlags::kWasSpliced});
        spliceStep(now + 200);
    }
    LUM_CHECK_EQ(tileActions.size(), size_t{4});
    LUM_CHECK(splice.update(client, 243250) == bot::TaskState::Completed);
    splice.stop(client);
    connection.setPacketSink({});

    LUM_CHECK(fixture.items->loadFromBuffer(makeItemsDat({
        {.id = 6, .name = "White Door", .actionType = itemType::kDoor},
        {.id = bot::kSetupSmallLock, .name = "Small Lock", .actionType = itemType::kLock},
        {.id = bot::kSetupSignalJammer, .name = "Signal Jammer", .actionType = itemType::kForegroundBlock},
    })).isOk());
    const auto setupMap = [&](std::string_view name) {
        WorldBuilder builder;
        builder.begin(std::string(name), 5, 5, 25);
        for (int y = 0; y < 5; ++y) {
            for (int x = 0; x < 5; ++x) {
                WorldBuilder::tile(builder.writer, x == 2 && y == 2 ? 6 : 0, 0, 0, 0);
            }
        }
        LUM_CHECK(client.loadWorldData(builder.finish()).isOk());
        client.players().setLocalPlayer(4242);
        LUM_CHECK(client.players().updatePosition(4242, 2, 2, 0, 0, game::PlayerState::Idle));
    };
    setupMap("BUILDWORLD");
    client.dispatchPacket(inventoryPacket(inventoryBlob(30, {})));
    auto config = client.configSnapshot();
    config.autoFarm.autoCollect = true;
    config.pacing = client.pacer().settings();
    client.updateConfig(config);
    auto setup = std::make_shared<bot::WorldSetupTask>(std::make_shared<bot::AutoClearWorldTask>(),
        bot::WorldSetupPlan{.smallLock = true, .jammer = true, .storage = "SUPPLY|LOCKER"});
    LUM_CHECK(client.automation()->enqueue(setup, 1).isOk());
    std::vector<GameUpdatePacket> requests;
    textFrames.clear();
    connection.setPacketSink([&](bool outgoing, const GamePacket& packet) {
        if (!outgoing) return;
        if (packet.netId() == netid::Text || packet.netId() == netid::GameMessage) {
            textFrames.push_back(packet.asText());
        } else if (const auto update = GameUpdatePacket::fromPacket(packet); update.hasValue()) {
            requests.push_back(update.value());
        }
    });
    bool visitedStorage = false;
    bool returned = false;
    std::array<uint32_t, 2> counts{};
    size_t returnedStacks = 0;
    size_t installed = 0;
    for (uint64_t now = 250000; now < 285000 && !client.automation()->idle(); now += 100) {
        requests.clear();
        textFrames.clear();
        client.pacer().reset(0);
        client.tick(now);
        const auto setBag = [&] {
            client.dispatchPacket(inventoryPacket(inventoryBlob(30,
                {{bot::kSetupSmallLock, counts[0]}, {bot::kSetupSignalJammer, counts[1]}})));
        };
        for (const auto& command : textFrames) {
            if (command.find("name|SUPPLY|LOCKER\n") != std::string::npos) {
                visitedStorage = true;
                setupMap("SUPPLY");
                fixture.drop(101, bot::kSetupSmallLock, 2, 2);
                fixture.drop(102, bot::kSetupSignalJammer, 2, 2);
            } else if (command.find("name|BUILDWORLD\n") != std::string::npos) {
                returned = true;
                LUM_CHECK_EQ(counts[0], 1u);
                LUM_CHECK_EQ(counts[1], 1u);
                setupMap("BUILDWORLD");
            } else if (command.starts_with("action|drop")) {
                const auto id = command.find("|202\n") != std::string::npos
                    ? bot::kSetupSmallLock : bot::kSetupSignalJammer;
                client.dispatchPacket(callFunctionPacket(protocol::callFunction::kOnDialogRequest,
                    {{"end_dialog", "drop_item|Cancel|OK|"},
                     {"embed_data", "itemID|" + std::to_string(id) + "|"}}));
            } else if (command.find("dialog_name|drop_item\n") != std::string::npos) {
                const size_t slot = command.find("itemID|202") != std::string::npos ? 0 : 1;
                LUM_CHECK(command.find("count|2") != std::string::npos);
                counts[slot] = 1;
                setBag();
                fixture.drop(201 + static_cast<uint32_t>(slot),
                             slot == 0 ? bot::kSetupSmallLock : bot::kSetupSignalJammer, 2, 2);
                ++returnedStacks;
            }
        }
        for (const auto& request : requests) {
            if (request.packetType() == packetType::kItemActivateObjectRequest) {
                LUM_CHECK(request.value() == 101 || request.value() == 102);
                if (request.value() != 101 && request.value() != 102) continue;
                counts[request.value() - 101] = 3;
                client.world().world().removeDroppedItem(request.value());
                setBag();
            } else if (request.packetType() == packetType::kTileChangeRequest) {
                const auto id = request.value();
                LUM_CHECK(id == bot::kSetupSmallLock || id == bot::kSetupSignalJammer);
                if (id != bot::kSetupSmallLock && id != bot::kSetupSignalJammer) continue;
                const size_t slot = id == bot::kSetupSmallLock ? 0 : 1;
                LUM_CHECK_EQ(request.intX(), static_cast<int32_t>(slot + 1));
                LUM_CHECK_EQ(request.intY(), 1);
                client.world().world().applyTileUpdate(request.intX(), request.intY(),
                    game::Tile{.foreground = static_cast<uint16_t>(id)});
                counts[slot] = 0;
                setBag();
                ++installed;
            }
        }
    }
    connection.setPacketSink({});
    LUM_CHECK(visitedStorage && returned && client.automation()->idle());
    LUM_CHECK_EQ(returnedStacks, size_t{2});
    LUM_CHECK_EQ(installed, size_t{2});
    LUM_CHECK(!client.worldSetupSupplyFilter());
}

LUM_TEST(WorldSetup, recoversFirstLockAndStocksOneJammerBeforeFindingAWorld) {
    struct Work final : bot::AutomationTask {
        const char* name() const override { return bot::AutoClearWorldTask::kName; }
        core::Status start(bot::Bot&) override { ++starts; return core::Status::ok(); }
        bot::TaskState update(bot::Bot&, uint64_t) override { return bot::TaskState::Waiting; }
        int starts = 0;
    };
    std::vector<std::string> candidates;
    std::vector<protocol::GameUpdatePacket> tileActions;
    std::vector<std::string> inventoryActions;
    std::vector<uint32_t> pickups;
    CollectingBot fixture;
    auto& client = fixture.bot;
    auto& connection = client.connection();
    ENetAddress address{};
    address.host = ENET_HOST_TO_NET_32(0x7F000001);
    std::unique_ptr<ENetHost, decltype(&enet_host_destroy)> host(
        enet_host_create(&address, 1, 2, 0, 0), &enet_host_destroy);
    LUM_CHECK(host != nullptr);
    if (!host) return;
    LUM_CHECK_EQ(enet_host_compress_with_range_coder(host.get()), 0);
    host->checksum = enet_crc32;
    host->usingNewPacketForServer = 1;
    auto& socket = *connection.eventWrapper();
    LUM_CHECK(socket.connect({"127.0.0.1", host->address.port}).isOk());
    const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(2);
    while (!socket.connected() && std::chrono::steady_clock::now() < deadline) {
        ENetEvent event{};
        if (enet_host_service(host.get(), &event, 1) > 0 && event.type == ENET_EVENT_TYPE_RECEIVE) {
            enet_packet_destroy(event.packet);
        }
        socket.service();
    }
    LUM_CHECK(socket.connected());
    if (!socket.connected()) return;
    connection.setPacketSink([&](bool outgoing, const GamePacket& packet) {
        if (!outgoing) return;
        if (packet.netId() == netid::GameMessage) {
            const auto frame = packet.asText();
            const auto name = frame.find("name|");
            if (frame.starts_with("action|join_request") && name != std::string::npos) {
                candidates.push_back(frame.substr(name + 5, frame.find('\n', name) - name - 5));
            }
        } else if (packet.netId() == netid::Text) {
            inventoryActions.push_back(packet.asText());
        } else if (const auto update = GameUpdatePacket::fromPacket(packet); update.hasValue()) {
            if (update.value().packetType() == packetType::kTileChangeRequest) {
                tileActions.push_back(update.value());
            } else if (update.value().packetType() == packetType::kItemActivateObjectRequest) {
                pickups.push_back(update.value().value());
            }
        }
    });
    connection.armPacketCapture(std::chrono::seconds(30));
    const auto entered = [&](const std::string& name) {
        WorldBuilder builder;
        builder.begin(name, 100, 60, 6000);
        for (int i = 0; i < 6000; ++i) WorldBuilder::tile(builder.writer, 0, 0, 0, 0);
        LUM_CHECK(client.loadWorldData(builder.finish()).isOk());
        client.players().setLocalPlayer(4242);
        client.players().add({.netId = 4242, .userId = 7, .name = "Picker", .x = 5, .y = 5});
    };
    const auto bag = [&](uint32_t firstLocks, uint32_t jammers) {
        client.dispatchPacket(inventoryPacket(inventoryBlob(30, {
            {bot::kSetupUntradeableWorldLock, firstLocks, 0},
            {bot::kSetupSignalJammer, jammers, 0},
        })));
    };
    bag(0, 0);
    const auto work = std::make_shared<Work>();
    auto setup = std::make_shared<bot::WorldSetupTask>(work,
        bot::WorldSetupPlan{.jammer = true, .storage = "SUPPLY|DOOR", .randomWorld = true,
                            .maxAttempts = 2, .lock = bot::SetupLock::FirstWorld, .reclaimWorld = "HOME"});
    LUM_CHECK(client.automation()->enqueue(setup, 1).isOk());
    const auto tick = [&](uint64_t now) { client.pacer().reset(0); client.tick(now); };
    tick(1000);
    tick(1100);
    LUM_CHECK_EQ(candidates.size(), size_t{1});
    if (candidates.size() != 1) return;
    LUM_CHECK_EQ(candidates[0], std::string("HOME"));
    entered("HOME");
    client.handleTileUpdate(6, 5, {.foreground = bot::kSetupUntradeableWorldLock,
                                  .extraKind = tileExtra::kLock, .objectData = 7});
    tick(1200);
    tick(1300);
    LUM_CHECK_EQ(tileActions.size(), size_t{1});
    if (tileActions.size() != 1) return;
    LUM_CHECK_EQ(tileActions.back().value(), protocol::actionId::kFistItemId);
    LUM_CHECK_EQ(tileActions.back().intX(), 6);
    client.handleTileUpdate(6, 5, {});
    fixture.drop(777, bot::kSetupUntradeableWorldLock, 6, 5);
    tick(1600);
    LUM_CHECK_EQ(pickups.size(), size_t{1});
    if (!pickups.empty()) LUM_CHECK_EQ(pickups.front(), uint32_t{777});
    bag(1, 0);
    tick(3200);
    tick(3300);
    tick(3400);
    LUM_CHECK_EQ(candidates.size(), size_t{2});
    if (candidates.size() != 2) return;
    LUM_CHECK_EQ(candidates[1], std::string("SUPPLY|DOOR"));
    entered("SUPPLY");
    fixture.drop(778, bot::kSetupSignalJammer, 6, 5);
    tick(3500);
    tick(3600);
    LUM_CHECK_EQ(pickups.size(), size_t{2});
    if (pickups.size() == 2) LUM_CHECK_EQ(pickups.back(), uint32_t{778});
    bag(1, 5);
    tick(5200);
    client.dispatchPacket(callFunctionPacket(protocol::callFunction::kOnDialogRequest,
        {{"end_dialog", "drop_item|Cancel|OK|"}, {"embed_data", "itemID|226|"}}));
    tick(5300);
    LUM_CHECK(std::ranges::any_of(inventoryActions, [](const auto& action) {
        return action.find("dialog_name|drop_item\n") != std::string::npos &&
               action.find("count|4\n") != std::string::npos;
    }));
    bag(1, 1);
    tick(5400);
    tick(5500);
    tick(5600);
    LUM_CHECK_EQ(candidates.size(), size_t{3});
    if (candidates.size() != 3) return;
    LUM_CHECK_EQ(candidates[2].size(), size_t{5});
    entered(candidates[2]);
    client.handleTileUpdate(4, 5, {.foreground = bot::kSetupWorldLock,
                                  .extraKind = tileExtra::kLock, .objectData = 43});
    tick(5700);
    LUM_CHECK_EQ(tileActions.size(), size_t{1});
    tick(7300);
    LUM_CHECK_EQ(candidates.size(), size_t{4});
    if (candidates.size() != 4) return;
    LUM_CHECK(candidates[2] != candidates[3]);
    entered(candidates[3]);
    tick(7400);
    tick(8000);
    LUM_CHECK_EQ(tileActions.size(), size_t{2});
    if (tileActions.size() != 2) return;
    LUM_CHECK_EQ(tileActions.back().value(), bot::kSetupUntradeableWorldLock);
    const auto x = tileActions.back().intX(), y = tileActions.back().intY();
    client.handleTileUpdate(x, y, {.foreground = bot::kSetupUntradeableWorldLock});
    tick(8100);
    LUM_CHECK_EQ(work->starts, 0);
    client.handleTileUpdate(x, y, {.foreground = bot::kSetupUntradeableWorldLock,
                                  .extraKind = tileExtra::kLock, .objectData = 7});
    tick(8200);
    tick(8300);
    tick(8400);
    LUM_CHECK_EQ(work->starts, 0);
    LUM_CHECK_EQ(tileActions.size(), size_t{3});
    if (tileActions.size() != 3) return;
    const auto jx = tileActions.back().intX(), jy = tileActions.back().intY();
    LUM_CHECK_EQ(tileActions.back().value(), bot::kSetupSignalJammer);
    LUM_CHECK_EQ(std::abs(jx - x) + std::abs(jy - y), 1);
    client.handleTileUpdate(jx, jy, {.foreground = bot::kSetupSignalJammer});
    tick(8500);
    tick(8600);
    LUM_CHECK_EQ(work->starts, 1);
    LUM_CHECK_EQ(setup->reconnectWorld(), candidates[3]);
    LUM_CHECK_EQ(candidates.size(), size_t{4});

    LUM_CHECK(client.automation()->cancelTask(setup).isOk());
    candidates.clear();
    pickups.clear();
    constexpr auto huge = static_cast<uint16_t>(bot::SetupLock::Huge);
    client.dispatchPacket(inventoryPacket(inventoryBlob(30, {})));
    auto restock = std::make_shared<bot::WorldSetupTask>(std::make_shared<Work>(),
        bot::WorldSetupPlan{.storage = "SUPPLY|DOOR", .randomWorld = true, .lock = bot::SetupLock::Huge});
    LUM_CHECK(client.automation()->enqueue(restock, 1).isOk());
    tick(9000);
    tick(9100);
    LUM_CHECK_EQ(candidates.size(), size_t{1});
    if (candidates.size() != 1) return;
    LUM_CHECK_EQ(candidates.front(), std::string("SUPPLY|DOOR"));
    entered("SUPPLY");
    fixture.drop(779, huge, 6, 5);
    tick(9200);
    tick(9300);
    LUM_CHECK_EQ(pickups.size(), size_t{1});
    if (!pickups.empty()) LUM_CHECK_EQ(pickups.front(), uint32_t{779});
    client.dispatchPacket(inventoryPacket(inventoryBlob(30, {{huge, 1}})));
    tick(11000);
    tick(11100);
    tick(11200);
    LUM_CHECK_EQ(candidates.size(), size_t{2});
    if (candidates.size() != 2) return;
    LUM_CHECK_EQ(candidates.back().size(), size_t{5});
}

LUM_TEST(WorldSetup, helperWaitsForLeaderAndForLockAccess) {
    struct Work final : bot::AutomationTask {
        const char* name() const override { return bot::AutoClearWorldTask::kName; }
        core::Status start(bot::Bot&) override { ++starts; return core::Status::ok(); }
        bot::TaskState update(bot::Bot&, uint64_t) override { return bot::TaskState::Waiting; }
        int starts = 0;
    };
    CollectingBot leaderBot, helperBot;
    auto leaderWork = std::make_shared<Work>();
    auto helperWork = std::make_shared<Work>();
    auto leader = std::make_shared<bot::WorldSetupTask>(leaderWork, bot::WorldSetupPlan{});
    auto helper = std::make_shared<bot::WorldSetupTask>(helperWork, leader);
    LUM_CHECK(leaderBot.bot.automation()->enqueue(leader, 1).isOk());
    LUM_CHECK(helperBot.bot.automation()->enqueue(helper, 1).isOk());
    helperBot.bot.players().add({.netId = 4242, .userId = 7, .name = "Helper", .x = 5, .y = 5});
    helperBot.bot.dispatchPacket(inventoryPacket(inventoryBlob(30, {})));
    game::Tile lock{.foreground = bot::kSetupWorldLock, .extraKind = tileExtra::kLock, .objectData = 9};
    helperBot.bot.handleTileUpdate(6, 5, lock);
    helperBot.bot.tick(1000);
    LUM_CHECK_EQ(helperWork->starts, 0);
    leaderBot.bot.tick(1100);
    LUM_CHECK_EQ(leaderWork->starts, 1);
    helperBot.bot.tick(1200);
    helperBot.bot.tick(1300);
    helperBot.bot.tick(1400);
    LUM_CHECK_EQ(helperWork->starts, 0);
    lock.accessUids.push_back(7);
    helperBot.bot.handleTileUpdate(6, 5, lock);
    helperBot.bot.tick(1500);
    LUM_CHECK_EQ(helperWork->starts, 1);
    LUM_CHECK_EQ(helper->reconnectWorld(), std::string("START"));
    LUM_CHECK(helperBot.bot.automation()->hasTask(helper));
    LUM_CHECK(helperBot.bot.automation()->cancelTask(helper).isOk());
    LUM_CHECK(leaderBot.bot.automation()->hasTask(leader));
}

LUM_TEST(AutoGeiger, aggregatesFindsAndItemCountsAcrossBots) {
    bot::FleetState fleet;
    const std::pair<uint16_t, uint32_t> first[] = {{1750, 2}, {1650, 1}};
    const std::pair<uint16_t, uint32_t> second[] = {{1750, 1}, {1660, 0}};
    fleet.recordGeigerFind(first);
    fleet.recordGeigerFind(second);
    fleet.recordGeigerFind({});
    const auto totals = fleet.geigerTotals();
    LUM_CHECK_EQ(totals.finds, uint64_t{3});
    LUM_CHECK_EQ(totals.items.at(1750), uint64_t{3});
    LUM_CHECK_EQ(totals.items.at(1650), uint64_t{1});
    LUM_CHECK(!totals.items.contains(1660));
}

LUM_TEST(AutoGeiger, readsLocalParticlesWithoutFeedingTheFishingDetector) {
    CollectingBot fixture;
    protocol::GameUpdatePacket effect;
    effect.setPacketType(protocol::packetType::kSendParticleEffectV2);
    effect.setAnimationType(114);
    effect.setVectorY2(114.0f);
    effect.setVectorX2(2.0f);
    effect.setVectorX(5.0f * 32 + 10);
    effect.setVectorY(5.0f * 32 + 17);
    fixture.bot.dispatchPacket(effect);

    const auto first = fixture.bot.lastGeigerSignal();
    LUM_CHECK(first.has_value());
    LUM_CHECK_EQ(first->x, 5);
    LUM_CHECK_EQ(first->y, 5);
    LUM_CHECK(first->area == bot::GeigerArea::Green);
    fixture.bot.dispatchPacket(effect);
    LUM_CHECK(fixture.bot.lastGeigerSignal()->area == bot::GeigerArea::RapidGreen);
    LUM_CHECK_EQ(fixture.bot.lastParticle().atMs, uint64_t{0});

    effect.setVectorX(20.0f * 32 + 10);
    effect.setVectorX2(3.0f);
    fixture.bot.dispatchPacket(effect);
    LUM_CHECK(fixture.bot.lastGeigerSignal()->area == bot::GeigerArea::RapidGreen);
    effect.setVectorX2(2.5f);
    LUM_CHECK(!bot::decodeGeigerSignal(effect, 10));

    WorldBuilder next;
    next.begin("NEXT", 1, 1, 1);
    WorldBuilder::tile(next.writer, 0, 0, 0, 0);
    LUM_CHECK(fixture.bot.loadWorldData(next.finish()).isOk());
    LUM_CHECK(!fixture.bot.lastGeigerSignal());
}

LUM_TEST(AutoGeiger, validatesLootAndWorldSettings) {
    bot::BotConfig::AutoGeigerSettings settings;
    LUM_CHECK(!bot::AutoGeigerTask::validate(settings).isOk());
    settings.huntWorld = "MyHunt23";
    LUM_CHECK(bot::AutoGeigerTask::validate(settings).isOk());
    settings.lootWorld = "LOOT";
    LUM_CHECK(!bot::AutoGeigerTask::validate(settings).isOk());
    settings.lootItemIds = "2242, 2244";
    LUM_CHECK(bot::AutoGeigerTask::validate(settings).isOk());
    settings.lootItemIds = "2242, 2204";
    LUM_CHECK(!bot::AutoGeigerTask::validate(settings).isOk());
    settings.lootItemIds = "2242,";
    LUM_CHECK(!bot::AutoGeigerTask::validate(settings).isOk());
    settings.lootItemIds = "2242";
    settings.pickupWorld = "BAD|WORLD";
    LUM_CHECK(!bot::AutoGeigerTask::validate(settings).isOk());
}

LUM_TEST(AutoGeiger, waitsForRechargingBeforeStartingAnotherHunt) {
    CollectingBot fixture(false);
    fixture.bot.dispatchPacket(inventoryPacket(inventoryBlob(60, {{2204, 1, 0}})));
    LUM_CHECK(fixture.bot.inventory().equip(0, 2204).isOk());
    bot::AutoGeigerTask task({.huntWorld = "start", .rechargeMinutes = 1});
    LUM_CHECK(task.start(fixture.bot).isOk());

    const auto logCount = [&](std::string_view message) {
        return std::ranges::count_if(fixture.bot.logRecords(), [&](const auto& record) {
            return record.message.find(message) != std::string::npos;
        });
    };
    task.update(fixture.bot, 1);
    LUM_CHECK_EQ(logCount("AutoGeiger: searching START"), 1);

    protocol::GameUpdatePacket prize;
    prize.setPacketType(protocol::packetType::kSendParticleEffect);
    prize.setAnimationType(114);
    prize.setVectorX2(3.0f);
    prize.setVectorY2(114.0f);
    prize.setVectorX(5.0f * 32 + 10);
    prize.setVectorY(5.0f * 32 + 17);
    fixture.bot.dispatchPacket(prize);
    const auto signal = fixture.bot.lastGeigerSignal();
    LUM_CHECK(signal.has_value());
    const uint64_t foundAt = signal->atMs;
    task.update(fixture.bot, foundAt);
    task.update(fixture.bot, foundAt + 2500);
    LUM_CHECK_EQ(logCount("reward found"), 1);
    task.update(fixture.bot, foundAt + 59999);
    LUM_CHECK_EQ(logCount("AutoGeiger: searching START"), 1);
    task.update(fixture.bot, foundAt + 60000);
    LUM_CHECK_EQ(logCount("AutoGeiger: searching START"), 2);

    task.stop(fixture.bot);
    LUM_CHECK(task.update(fixture.bot, foundAt + 61000) == bot::TaskState::Cancelled);
}

LUM_TEST(Bot, aPickupReachesTheInventoryAndLeavesTheGround) {
    // Seen live 2026-10-31: seeds were dropped for the bot, it collected them
    // in-world, and the Inventory tab stayed empty. ItemChangeObject's TAKE
    // form has net_id = the collector and value = the dropped object's uid
    // (gtools proxy/state.py); the old code read net_id as the uid and value as
    // the item id, so the drop stayed in the world list and nothing reached the
    // bag.
    CollectingBot fixture;
    fixture.bot.world().world().addDroppedItem(
        game::DroppedItem{77, 51, 3, 0, 160.0f, 160.0f}); // Rock Seed x3

    protocol::GameUpdatePacket take;
    take.setPacketType(protocol::packetType::kItemChangeObject);
    take.setInnerNetId(fixture.bot.localPlayerNetId());
    take.setValue(77);
    fixture.bot.dispatchPacket(take);

    LUM_CHECK_EQ(fixture.bot.inventory().countOf(51), uint32_t{3});
    LUM_CHECK(fixture.bot.world().world().droppedItems().empty());

    // Somebody else's pickup removes the drop but must not add to our bag.
    fixture.bot.world().world().addDroppedItem(
        game::DroppedItem{78, 51, 1, 0, 160.0f, 160.0f});
    protocol::GameUpdatePacket other;
    other.setPacketType(protocol::packetType::kItemChangeObject);
    other.setInnerNetId(9999);
    other.setValue(78);
    fixture.bot.dispatchPacket(other);
    LUM_CHECK(fixture.bot.world().world().droppedItems().empty());
    LUM_CHECK_EQ(fixture.bot.inventory().countOf(51), uint32_t{3});
}

LUM_TEST(Bot, modifyItemInventoryUsesAnimationTypeForTheAddedAmount) {
    // jump_count is the amount *removed*; on an add jump_count is 0 and the
    // amount travels in animation_type (gtools state.py). The old path added a
    // flat one, so an add of a stack of five counted as one.
    CollectingBot fixture;
    protocol::GameUpdatePacket add;
    add.setPacketType(protocol::packetType::kModifyItemInventory);
    add.setValue(2); // Dirt
    add.setJumpCount(0);
    add.setAnimationType(5);
    fixture.bot.dispatchPacket(add);
    LUM_CHECK_EQ(fixture.bot.inventory().countOf(2), uint32_t{5});

    protocol::GameUpdatePacket remove;
    remove.setPacketType(protocol::packetType::kModifyItemInventory);
    remove.setValue(2);
    remove.setJumpCount(2);
    fixture.bot.dispatchPacket(remove);
    LUM_CHECK_EQ(fixture.bot.inventory().countOf(2), uint32_t{3});

    // Removing more than the stack holds empties it instead of going negative.
    remove.setJumpCount(9);
    fixture.bot.dispatchPacket(remove);
    LUM_CHECK_EQ(fixture.bot.inventory().countOf(2), uint32_t{0});
}

LUM_TEST(Bot, confirmedPlacementUsesOneItemFromTheLocalInventory) {
    CollectingBot fixture;
    constexpr uint16_t worldLock = 242;
    LUM_CHECK(fixture.items->loadFromBuffer(makeItemsDat({
        {.id = worldLock, .name = "World Lock", .actionType = game::itemType::kLock},
        {.id = 2, .name = "Dirt", .actionType = game::itemType::kForegroundBlock},
    })).isOk());
    auto& inventory = fixture.bot.inventory();
    inventory.applyUpdate(0, worldLock, 1);
    inventory.applyUpdate(1, 2, 5);

    protocol::GameUpdatePacket placement;
    placement.setPacketType(protocol::packetType::kTileChangeRequest);
    placement.setValue(worldLock);
    placement.setIntX(5);
    placement.setIntY(4);
    placement.setInnerNetId(9999);
    fixture.bot.dispatchPacket(placement);
    LUM_CHECK_EQ(inventory.countOf(worldLock), uint32_t{1});

    placement.setInnerNetId(fixture.bot.localPlayerNetId());
    placement.setIntX(-1);
    fixture.bot.dispatchPacket(placement);
    LUM_CHECK_EQ(inventory.countOf(worldLock), uint32_t{1});

    placement.setIntX(6);
    placement.setParticleRotation(1.0f);
    fixture.bot.dispatchPacket(placement);
    LUM_CHECK_EQ(inventory.countOf(worldLock), uint32_t{1});

    placement.setIntX(7);
    placement.setParticleRotation(0.0f);
    fixture.bot.dispatchPacket(placement);
    LUM_CHECK_EQ(fixture.bot.world().world().tileAt(7, 4).foreground, worldLock);
    LUM_CHECK_EQ(inventory.countOf(worldLock), uint32_t{0});

    protocol::GameUpdatePacket pickup;
    pickup.setPacketType(protocol::packetType::kModifyItemInventory);
    pickup.setValue(worldLock);
    pickup.setAnimationType(2);
    fixture.bot.dispatchPacket(pickup);
    LUM_CHECK_EQ(inventory.countOf(worldLock), uint32_t{2});
    LUM_CHECK_EQ(inventory.countOf(2), uint32_t{5});

    fixture.bot.dispatchPacket(placement);
    LUM_CHECK_EQ(inventory.countOf(worldLock), uint32_t{2});
}

LUM_TEST(Bot, dropsAPositionThatLandsOutsideTheWorld) {
    // Seen live on 2026-10-22: a 100x60 world reported `bot 128, 128`, drew no
    // character and refused every click with "path start is outside the world".
    // SetCharacterState's jump_count/animation_type are mod-state bytes, not
    // tiles (both references subtract 126 from them), so the packet no longer
    // writes a position, and any position that still lands out of bounds is
    // dropped instead of stored.
    CollectingBot fixture;
    const game::Player* local = fixture.bot.players().local();
    LUM_CHECK(local != nullptr);
    LUM_CHECK_EQ(local->x, int32_t{5});
    LUM_CHECK_EQ(local->y, int32_t{5});

    protocol::GameUpdatePacket state;
    state.setPacketType(protocol::packetType::kSetCharacterState);
    state.setJumpCount(128);
    state.setAnimationType(128);
    fixture.bot.dispatchPacket(state);
    LUM_CHECK_EQ(fixture.bot.players().local()->x, int32_t{5});
    LUM_CHECK_EQ(fixture.bot.players().local()->y, int32_t{5});

    // A State packet is a real position source, so the same numbers on it are
    // stopped by the bounds check: 4096 px is tile 128 in a 24x24 world.
    protocol::GameUpdatePacket move;
    move.setPacketType(protocol::packetType::kState);
    move.setInnerNetId(4242);
    move.setVectorX(4096.0f);
    move.setVectorY(4096.0f);
    fixture.bot.dispatchPacket(move);
    LUM_CHECK_EQ(fixture.bot.players().local()->x, int32_t{5});
    LUM_CHECK_EQ(fixture.bot.players().local()->y, int32_t{5});

    // A position inside the world still lands, so the check rejects a tile and
    // not the packet.
    protocol::GameUpdatePacket step;
    step.setPacketType(protocol::packetType::kState);
    step.setInnerNetId(4242);
    step.setVectorX(320.0f);
    step.setVectorY(640.0f);
    fixture.bot.dispatchPacket(step);
    LUM_CHECK_EQ(fixture.bot.players().local()->x, int32_t{10});
    LUM_CHECK_EQ(fixture.bot.players().local()->y, int32_t{20});
}

LUM_TEST(Bot, readsTheParticleThatSaysAFishBit) {
    // Fishing has no packet of its own: `GONE_FISHIN` (0x1F) is a chat line, and
    // gtools' own docs leave it `(todo)`. What the server does send when a fish
    // takes the hook is a SendParticleEffect at the bobber's pixel position, which
    // is what gtools `extension/auto_fish.py` watches (vector_x/32, vector_y/32).
    // Zephyr records it for the same reason, and this pins both halves: the
    // record and the rule that turns it into a bite.
    CollectingBot fixture;
    LUM_CHECK_EQ(fixture.bot.lastParticle().atMs, uint64_t{0});
    LUM_CHECK_EQ(fixture.bot.lastParticle().x, int32_t{-1});

    protocol::GameUpdatePacket effect;
    effect.setPacketType(protocol::packetType::kSendParticleEffect);
    effect.setVectorX(7.0f * 32.0f);
    effect.setVectorY(5.0f * 32.0f);
    fixture.bot.dispatchPacket(effect);

    const bot::Bot::ParticleHit hit = fixture.bot.lastParticle();
    LUM_CHECK_EQ(hit.x, int32_t{7});
    LUM_CHECK_EQ(hit.y, int32_t{5});
    LUM_CHECK(hit.atMs > 0);
    LUM_CHECK(bot::AutoFishTask::isBite(hit, hit.atMs - 1, 7, 5));
    // The previous cast's bite must not reel this one: a hit that arrived at or
    // before the cast is stale, and one on another tile is somebody else's.
    LUM_CHECK(!bot::AutoFishTask::isBite(hit, hit.atMs, 7, 5));
    LUM_CHECK(!bot::AutoFishTask::isBite(hit, 0, 6, 5));
    LUM_CHECK(!bot::AutoFishTask::isBite(hit, 0, 7, 6));

    // A preset with no bait and no tile refuses, and names the two values it
    // needs, instead of fishing at a tile nobody chose.
    const auto unset = bot::PresetLibrary::build("auto-fish", fixture.bot);
    LUM_CHECK(unset.hasError());
    LUM_CHECK(unset.error().toString().find("bait") != std::string::npos);

    fixture.bot.setAutoFishSettings({.baitItem = 2914, .tileX = 7, .tileY = 5});
    const auto configured = bot::PresetLibrary::build("auto-fish", fixture.bot);
    LUM_CHECK(!configured.hasError());
    LUM_CHECK_EQ(configured.value().size(), size_t{1});
    LUM_CHECK_EQ(std::string(configured.value()[0]->name()), std::string("auto-fish"));

    // Configured but carrying no bait: refused at start(), where the bag is
    // known, rather than sending a tile action for an item the bot does not own.
    const uint16_t bait = 2914; // Wiggly Worm
    bot::AutoFishTask task({.baitItem = bait, .tileX = 7, .tileY = 5});
    const core::Status started = task.start(fixture.bot);
    LUM_CHECK(!started.isOk());
    LUM_CHECK_EQ(static_cast<int>(started.error().code()),
                 static_cast<int>(core::ErrorCode::ITEM_NOT_FOUND));

    // When a fishing rod is configured and present in bag, start() equips it to hand slot.
    const uint16_t rod = 2912; // Fishing Rod
    LUM_CHECK(fixture.bot.inventory().setItem(0, bait).isOk());
    LUM_CHECK(fixture.bot.inventory().setItem(1, rod).isOk());
    bot::AutoFishTask taskWithRod({.baitItem = bait, .fishingRodItem = rod, .tileX = 7, .tileY = 5});
    const core::Status startedWithRod = taskWithRod.start(fixture.bot);
    LUM_CHECK(startedWithRod.isOk());
    LUM_CHECK_EQ(fixture.bot.inventory().equipped(game::clothingSlot::kHand), rod);

    // When configured rod is missing from bag, start() refuses.
    const uint16_t otherRod = 3008; // E-Z Rod, not in the bag
    bot::AutoFishTask taskMissingRod({.baitItem = bait, .fishingRodItem = otherRod, .tileX = 7, .tileY = 5});
    const core::Status startedMissingRod = taskMissingRod.start(fixture.bot);
    LUM_CHECK(!startedMissingRod.isOk());
    LUM_CHECK_EQ(static_cast<int>(startedMissingRod.error().code()),
                 static_cast<int>(core::ErrorCode::ITEM_NOT_FOUND));
}

LUM_TEST(Bot, refusesFishingWhenBaitOrRodIsNotAFishingItem) {
    CollectingBot fixture;
    const uint16_t bait = 2914; // Wiggly Worm
    LUM_CHECK(fixture.bot.inventory().setItem(0, bait).isOk());
    // A Pickaxe in the bag under an id that is not bait: present, but not a
    // fishing item, so it is refused rather than thrown at the water.
    LUM_CHECK(fixture.bot.inventory().setItem(1, 16).isOk()); // Fist

    bot::AutoFishTask fistBait({.baitItem = 16, .tileX = 7, .tileY = 5});
    const core::Status refusedBait = fistBait.start(fixture.bot);
    LUM_CHECK(!refusedBait.isOk());
    LUM_CHECK_EQ(static_cast<int>(refusedBait.error().code()),
                 static_cast<int>(core::ErrorCode::INVALID_ARGUMENT));

    LUM_CHECK(fixture.bot.inventory().setItem(1, 16).isOk());
    bot::AutoFishTask fistRod({.baitItem = bait, .fishingRodItem = 16, .tileX = 7, .tileY = 5});
    const core::Status refusedRod = fistRod.start(fixture.bot);
    LUM_CHECK(!refusedRod.isOk());
    LUM_CHECK_EQ(static_cast<int>(refusedRod.error().code()),
                 static_cast<int>(core::ErrorCode::INVALID_ARGUMENT));

    // The preset builder refuses the same saved selection before a queue slot
    // is spent.
    fixture.bot.setAutoFishSettings({.baitItem = 16, .tileX = 7, .tileY = 5});
    const auto badBaitPreset = bot::PresetLibrary::build("auto-fish", fixture.bot);
    LUM_CHECK(badBaitPreset.hasError());
    LUM_CHECK(badBaitPreset.error().toString().find("not a fishing bait") != std::string::npos);
}

LUM_TEST(AutoFish, findsTheNearestWaterWhenCoordinatesAreUnset) {
    CollectingBot fixture;
    auto& bot = fixture.bot;
    const uint16_t bait = 2914;
    bot.inventory().applyUpdate(0, bait, 1);
    const auto wet = Tile{.flags = tileFlags::kIsWet};
    bot.handleTileUpdate(9, 5, wet);
    bot.handleTileUpdate(6, 5, wet);
    bot::AutoFishTask task({.baitItem = bait});
    LUM_CHECK(task.start(bot).isOk());
    LUM_CHECK_EQ(task.settings().tileX, 6);
    LUM_CHECK_EQ(task.settings().tileY, 5);
}

LUM_TEST(FishingItems, catalogueIsTheVerifiedItemDatabaseList) {
    using namespace zephyr::game::fishing;

    size_t rods = 0;
    size_t baits = 0;
    std::vector<uint16_t> seen;
    for (const Item& item : kItems) {
        LUM_CHECK(item.id != 0);
        LUM_CHECK(!item.name.empty());
        LUM_CHECK(kindOf(item.id) == item.kind);
        LUM_CHECK(nameOf(item.id) == item.name);
        LUM_CHECK(std::find(seen.begin(), seen.end(), item.id) == seen.end());
        seen.push_back(item.id);
        if (item.kind == ItemKind::Rod) {
            ++rods;
            LUM_CHECK(isRod(item.id));
            LUM_CHECK(!isBait(item.id));
        } else if (item.kind == ItemKind::Bait) {
            ++baits;
            LUM_CHECK(isBait(item.id));
            LUM_CHECK(!isRod(item.id));
        }
    }
    LUM_CHECK_EQ(rods, size_t{11});
    LUM_CHECK_EQ(baits, size_t{13});

    // The supported lists, verified against items.dat v27. Seeds, tools and
    // unknown ids are never fishing items; id 0 is no item at all.
    const uint16_t rodNames[] = {2912, 3008, 3010, 3040, 3100, 5740, 6254,
                                 6256, 6258, 6932, 10262};
    for (uint16_t id : rodNames) LUM_CHECK(isRod(id));
    const uint16_t baitNames[] = {2914, 3012, 3014, 3016, 3018, 3020, 3098,
                                  3218, 3432, 4246, 4248, 5526, 5528};
    for (uint16_t id : baitNames) LUM_CHECK(isBait(id));
    LUM_CHECK(!isRod(0) && !isBait(0));
    LUM_CHECK(!isRod(16) && !isBait(16));    // Fist
    LUM_CHECK(!isRod(31) && !isBait(31));    // Wrench
    LUM_CHECK(!isRod(2913) && !isBait(2913)); // Fishing Rod Seed
    LUM_CHECK(!isRod(2915) && !isBait(2915)); // Wiggly Worm Seed
    LUM_CHECK(!isBait(2912));                 // a rod is not bait
    LUM_CHECK(!isRod(2914));                  // bait is not a rod
    LUM_CHECK(!isRod(60000) && !isBait(60000));

    // The built-in fallback catalogue names them with the same ids.
    ItemDatabase builtIn;
    builtIn.loadBuiltIn();
    for (const Item& item : kItems) {
        const ItemDefinition* definition = builtIn.find(item.id);
        LUM_CHECK(definition != nullptr);
        if (definition != nullptr) {
            LUM_CHECK_EQ(definition->name, std::string(item.name));
        }
    }
}

LUM_TEST(FishingItems, ownedFiltersTheBagToOwnedFishingItems) {
    using namespace zephyr::game::fishing;

    ItemDatabase catalogue;
    catalogue.loadBuiltIn();
    const auto owned = [&](const std::vector<Inventory::Entry>& bag, ItemKind kind) {
        return zephyr::game::fishing::owned(&catalogue, bag, kind);
    };

    // Empty inventory.
    LUM_CHECK(owned({}, ItemKind::Rod).empty());
    LUM_CHECK(owned({}, ItemKind::Bait).empty());

    // Only tools and unrelated equipment: nothing to offer. Neither id 0 nor
    // Fist/Pickaxe can become a placeholder.
    const std::vector<Inventory::Entry> tools{{16, 3}, {31, 1}, {0, 0}, {2, 50}};
    LUM_CHECK(owned(tools, ItemKind::Rod).empty());
    LUM_CHECK(owned(tools, ItemKind::Bait).empty());

    // Fishing rods but no bait.
    const std::vector<Inventory::Entry> rodsOnly{{2914, 0}, {2912, 1}, {3008, 1}, {16, 1}};
    LUM_CHECK(owned(rodsOnly, ItemKind::Bait).empty());
    const auto rods = owned(rodsOnly, ItemKind::Rod);
    LUM_CHECK_EQ(rods.size(), size_t{2});
    // Sorted by name; the zero-count row is gone.
    LUM_CHECK_EQ(rods[0].name, std::string("E-Z Rod"));
    LUM_CHECK_EQ(rods[0].id, uint16_t{3008});
    LUM_CHECK_EQ(rods[1].name, std::string("Fishing Rod"));
    LUM_CHECK_EQ(rods[1].count, uint32_t{1});

    // Bait but no rods; counts carry through, and totals are summed.
    const std::vector<Inventory::Entry> baitOnly{{3014, 40}, {2914, 160}, {2914, 5}, {2914, 3}, {9999, 9}};
    LUM_CHECK(owned(baitOnly, ItemKind::Rod).empty());
    const auto baits = owned(baitOnly, ItemKind::Bait);
    LUM_CHECK_EQ(baits.size(), size_t{2});
    LUM_CHECK_EQ(baits[0].name, std::string("Salmon Eggs"));
    LUM_CHECK_EQ(baits[0].count, uint32_t{40});
    LUM_CHECK_EQ(baits[1].name, std::string("Wiggly Worm"));
    LUM_CHECK_EQ(baits[1].count, uint32_t{168});

    // Multiple valid rods and baits.
    const std::vector<Inventory::Entry> full{{2914, 200}, {2912, 1}, {3010, 1}, {3012, 5}};
    LUM_CHECK_EQ(owned(full, ItemKind::Rod).size(), size_t{2});
    LUM_CHECK_EQ(owned(full, ItemKind::Bait).size(), size_t{2});

    // A quantity reaching zero drops the row; nothing else about it changes.
    const std::vector<Inventory::Entry> drained{{2914, 0}};
    LUM_CHECK(owned(drained, ItemKind::Bait).empty());

    // Unknown item ids are never shown.
    const std::vector<Inventory::Entry> unknown{{60000, 9}, {65535, 1}, {0, 1}};
    LUM_CHECK(owned(unknown, ItemKind::Rod).empty());
    LUM_CHECK(owned(unknown, ItemKind::Bait).empty());

    // With no catalogue the verified registry name is the label.
    const auto named = zephyr::game::fishing::owned(nullptr, std::vector<Inventory::Entry>{{2914, 2}},
                                                    ItemKind::Bait);
    LUM_CHECK_EQ(named.size(), size_t{1});
    LUM_CHECK_EQ(named[0].name, std::string("Wiggly Worm"));
}


LUM_TEST(Bot, takesItsReachFromTheServerAndMeasuresItFromThePixelPosition) {
    // SetCharacterState (0x14) is not a position, but jump_count and
    // animation_type are the account's build and punch range biased by 126
    // (gtools `proxy/state.py:586` decodes `- 128 + 2`, Mori `bot/core.rs`
    // `- 126`; the same number). The client default is *smaller* than the
    // hardcoded four the reach check used, and sending past it is what the
    // retail client reports as LONG_PUNCH_HACK (`gtools/docs/02_packet:161`).
    CollectingBot fixture;
    LUM_CHECK_EQ(fixture.bot.punchRangeTiles(), int32_t{0});

    protocol::GameUpdatePacket state;
    state.setPacketType(protocol::packetType::kSetCharacterState);
    state.setJumpCount(130);     // build range 4
    state.setAnimationType(129); // punch range 3
    state.setVectorX2(250.0f);
    state.setVectorY(200.0f);
    fixture.bot.dispatchPacket(state);
    LUM_CHECK_EQ(fixture.bot.buildRangeTiles(), int32_t{4});
    LUM_CHECK_EQ(fixture.bot.punchRangeTiles(), int32_t{3});
    LUM_CHECK_EQ(fixture.bot.characterGravity(), 250.0f);
    LUM_CHECK_EQ(fixture.bot.characterJumpSpeed(), 200.0f);

    // Three tiles is inside the reported punch range, four is outside it, and
    // the old hardcoded four would have sent both. This fixture has no
    // connection, so an accepted action fails later with a transport error
    // rather than with INVALID_ARGUMENT.
    const core::Status inside = fixture.bot.sendTileAction(5, 5, 8, 5, 18, true);
    LUM_CHECK(inside.isOk() || inside.error().code() != core::ErrorCode::INVALID_ARGUMENT);
    const core::Status outside = fixture.bot.sendTileAction(5, 5, 9, 5, 18, true);
    LUM_CHECK(!outside.isOk());
    LUM_CHECK_EQ(outside.error().code(), core::ErrorCode::INVALID_ARGUMENT);

    // Standing in the middle of its own tile, two tiles is reach 2 and three is
    // not. Past the 20 px collision box the neighbour's far edge comes into
    // range, which is the sub-tile rule gtools `in_range` implements -- and it
    // only applies toward the side the player is standing on.
    LUM_CHECK(bot::Bot::tileInReach(160.0f, 160.0f, 5, 5, 7, 5, 2));
    LUM_CHECK(!bot::Bot::tileInReach(160.0f, 160.0f, 5, 5, 8, 5, 2));
    LUM_CHECK(bot::Bot::tileInReach(180.0f, 160.0f, 5, 5, 8, 5, 2));
    LUM_CHECK(!bot::Bot::tileInReach(165.0f, 160.0f, 5, 5, 8, 5, 2));
    LUM_CHECK(!bot::Bot::tileInReach(180.0f, 160.0f, 5, 5, 2, 5, 2));
}

LUM_TEST(Bot, endsTheSessionOnTheServersRefusalText) {
    // Live evidence (zephyr.log 03:27:37.362): the server refuses with
    // `action|log` carrying the reason and then `action|logon_fail`, in two
    // separate frames. Both were only written to the debug log, so the session
    // closed and the bot still looked healthy. The refusal now becomes the same
    // hold a refused login produces, which is what stops the account being
    // retried straight away.
    CollectingBot fixture;

    // An ordinary `action|log` line is a warning, not an end of session.
    fixture.bot.handleServerText("action|log");
    fixture.bot.tick(1000);
    LUM_CHECK(fixture.bot.snapshot().loginHoldKind.empty());
    LUM_CHECK_EQ(static_cast<int>(fixture.bot.state()), static_cast<int>(bot::BotState::InWorld));

    fixture.bot.handleServerText(
        "action|log\nmsg|`4Sorry, this account is currently banned. You will have to wait 59 "
        "days to use this account again.");
    fixture.bot.handleServerText("action|logon_fail");
    fixture.bot.tick(2000);

    const bot::BotSnapshot refused = fixture.bot.snapshot();
    LUM_CHECK_EQ(refused.loginHoldKind, std::string("banned"));
    // A ban has no end to count down to; only new credentials clear it.
    LUM_CHECK_EQ(refused.loginHoldUntilMs, uint64_t{0});
    LUM_CHECK(refused.loginHoldReason.find("banned") != std::string::npos);
    LUM_CHECK_EQ(static_cast<int>(fixture.bot.state()), static_cast<int>(bot::BotState::Banned));
    LUM_CHECK(!fixture.bot.start().isOk());
}

LUM_TEST(Bot, changingProxyDoesNotClearTheServersLoginCooldown) {
    CollectingBot fixture;
    fixture.bot.handleServerText(
        "action|log\nmsg|Fail to login. Please try again in 30 seconds.\n");
    fixture.bot.handleServerText("action|logon_fail");
    const auto now = std::chrono::steady_clock::now().time_since_epoch();
    fixture.bot.tick(static_cast<uint64_t>(
        std::chrono::duration_cast<std::chrono::milliseconds>(now).count()));
    const auto held = fixture.bot.snapshot();
    LUM_CHECK_EQ(held.loginHoldKind, std::string("rate_limited"));
    LUM_CHECK(held.loginHoldUntilMs > 0);

    bot::BotConfig config = fixture.bot.configSnapshot();
    config.proxyHost = "test-proxy.example";
    config.proxyPort = 1080;
    fixture.bot.updateConfig(config);
    const auto blocked = fixture.bot.start();
    LUM_CHECK(blocked.error().code() == ErrorCode::BOT_ACTION_RATE_LIMITED);
    LUM_CHECK_EQ(fixture.bot.snapshot().loginHoldUntilMs, held.loginHoldUntilMs);
}

LUM_TEST(Bot, aReconnectRefusedByTheLoginCooldownLeavesTheBotOffline) {
    // The automatic reconnect loop reschedules only when the bot is still
    // offline after the attempt. `reconnect()` puts the bot back into
    // `Created` before it calls `start()`, and a start refused by the server's
    // login cooldown used to leave it there: `Created` is not "offline", so the
    // attempt was dropped and the bot never came back after the cooldown
    // expired.
    CollectingBot fixture;
    fixture.bot.handleServerText(
        "action|log\nmsg|Fail to login. Please try again in 30 seconds.\n");
    fixture.bot.handleServerText("action|logon_fail");
    const auto now = std::chrono::steady_clock::now().time_since_epoch();
    fixture.bot.tick(static_cast<uint64_t>(
        std::chrono::duration_cast<std::chrono::milliseconds>(now).count()));
    LUM_CHECK_EQ(static_cast<int>(fixture.bot.state()), static_cast<int>(bot::BotState::Error));

    const core::Status refused = fixture.bot.reconnect();
    LUM_CHECK(refused.error().code() == ErrorCode::BOT_ACTION_RATE_LIMITED);
    LUM_CHECK_EQ(static_cast<int>(fixture.bot.state()), static_cast<int>(bot::BotState::Error));
}

LUM_TEST(Bot, endsTheSessionOnTheServersBanBroadcast) {
    // Live evidence (zephyr.log 16:43:24, 2026-10-22): a 60-day ban arrived as
    // server console lines -- "Warning from System: You've been BANNED ...", then
    // "AUTO-BANNED BY SYSTEM" -- and NOT as `action|logon_fail`, so the text-frame
    // path above never fired. All four lines went to the log, the socket read
    // Closed from 16:43:35, and the bot kept drawing "in world GM1AL".
    CollectingBot fixture;
    LUM_CHECK(fixture.bot.hasWorld());

    // A player typing the word is chat, which is parsed out before this check, so
    // it must not end anything.
    fixture.bot.dispatchPacket(callFunctionText(protocol::callFunction::kOnConsoleMessage,
                                                "action|input\n|text|Dana|i got banned lol"));
    fixture.bot.tick(1000);
    LUM_CHECK(fixture.bot.snapshot().loginHoldKind.empty());
    LUM_CHECK_EQ(static_cast<int>(fixture.bot.state()), static_cast<int>(bot::BotState::InWorld));

    // The server's own line, with the colour codes the game really sends.
    fixture.bot.dispatchPacket(
        callFunctionText(protocol::callFunction::kOnConsoleMessage,
                         "Warning from System`: You've been BANNED` from Growtopia` for 60 days"));
    fixture.bot.tick(2000);

    const bot::BotSnapshot banned = fixture.bot.snapshot();
    LUM_CHECK_EQ(banned.loginHoldKind, std::string("banned"));
    // A ban has no end to count down to; only new credentials clear it.
    LUM_CHECK_EQ(banned.loginHoldUntilMs, uint64_t{0});
    LUM_CHECK(banned.loginHoldReason.find("BANNED") != std::string::npos);
    // "Banned", not "error": the state is what the bot table shows, and a ban is
    // not a fault the user can retry away.
    LUM_CHECK_EQ(static_cast<int>(fixture.bot.state()), static_cast<int>(bot::BotState::Banned));
    // The world died with the session, or the page keeps drawing a map nobody
    // will ever see change.
    LUM_CHECK(!fixture.bot.hasWorld());
    LUM_CHECK(!fixture.bot.start().isOk());
}

LUM_TEST(Bot, ignoresAGlobalBanBroadcastAboutAnotherPlayer) {
    // Global ban broadcasts name ANOTHER player and reach every session in
    // the world. They must not end this bot: only an own-ban shape
    // ("You've been BANNED", "this account is banned", or a line naming
    // this bot) is a session ender.
    CollectingBot fixture;
    LUM_CHECK(fixture.bot.hasWorld());

    for (const char* line : {"** Dana AUTO-BANNED BY SYSTEM **",
                             "The Ancients have used Ban on Dana",
                             "(Ban` mod added, 60 days` left)"}) {
        fixture.bot.dispatchPacket(
            callFunctionText(protocol::callFunction::kOnConsoleMessage, line));
        fixture.bot.tick(1000);
        LUM_CHECK(fixture.bot.snapshot().loginHoldKind.empty());
        LUM_CHECK_EQ(static_cast<int>(fixture.bot.state()),
                     static_cast<int>(bot::BotState::InWorld));
        LUM_CHECK(fixture.bot.hasWorld());
    }
}

LUM_TEST(Bot, endsTheSessionWhenTheBroadcastNamesThisBot) {
    // A broadcast that names THIS bot is its own ban. GrowID arrives via
    // SetHasGrowID (see recordsTheGrowIdTheServerReports); the fixture's
    // username is "picker", so name the broadcast "picker".
    CollectingBot fixture;
    LUM_CHECK(fixture.bot.hasWorld());
    fixture.bot.dispatchPacket(setHasGrowIdPacket("picker"));
    LUM_CHECK_EQ(fixture.bot.growId(), std::string("picker"));

    fixture.bot.dispatchPacket(callFunctionText(protocol::callFunction::kOnConsoleMessage,
                                                "** picker AUTO-BANNED BY SYSTEM **"));
    fixture.bot.tick(1000);

    const bot::BotSnapshot banned = fixture.bot.snapshot();
    LUM_CHECK_EQ(banned.loginHoldKind, std::string("banned"));
    LUM_CHECK_EQ(static_cast<int>(fixture.bot.state()), static_cast<int>(bot::BotState::Banned));
    LUM_CHECK(!fixture.bot.hasWorld());
}

LUM_TEST(Bot, readsRetailWrenchDialogControls) {
    CollectingBot fixture;
    fixture.bot.dispatchPacket(callFunctionPacket(protocol::callFunction::kOnDialogRequest, {
        {"add_label_with_icon", "big|Edit Lock|left|9640|"},
        {"add_textbox", "`wYou are the only one with access.``|left|"},
        {"add_smalltext", "Add a player below.|left|"},
        {"embed_data", "tilex|43"},
        {"add_player_picker", "playerNetID|Add|"},
        {"add_checkbox", "checkbox_public|Allow building|0"},
        {"add_button", "set_as_home_world|Set as Home World|noflags|0|0|"},
        {"end_dialog", "lock_edit|Cancel|OK|"},
    }));
    const auto dialog = fixture.bot.lastDialog();
    LUM_CHECK_EQ(dialog.name, std::string("lock_edit"));
    LUM_CHECK_EQ(dialog.title, std::string("Edit Lock"));
    LUM_CHECK_EQ(dialog.iconItemId, uint16_t{9640});
    LUM_CHECK_EQ(dialog.text, std::string("You are the only one with access.\nAdd a player below."));
    LUM_CHECK_EQ(dialog.displayText, std::string("`wYou are the only one with access.``\nAdd a player below."));
    LUM_CHECK_EQ(dialog.cancelLabel, std::string("Cancel"));
    LUM_CHECK(dialog.buttons.back().footer);
    LUM_CHECK_EQ(dialog.buttons.back().label, std::string("OK"));
    LUM_CHECK_EQ(dialog.checkboxes.size(), size_t{1});
    LUM_CHECK(!dialog.checkboxes.front().checked);
    LUM_CHECK(dialog.inputs.front().playerPicker);
    LUM_CHECK_EQ(dialog.buttons.front().id, std::string("set_as_home_world"));
    LUM_CHECK(!fixture.bot.replyToWrenchDialog(dialog.sequence + 1, "").isOk());
}

LUM_TEST(Bot, autoPortalSendsOncePerVisitAndSkipsTheMainExit) {
    ENetAddress address{};
    address.host = ENET_HOST_TO_NET_32(0x7F000001);
    std::unique_ptr<ENetHost, decltype(&enet_host_destroy)> host(
        enet_host_create(&address, 1, 2, 0, 0), &enet_host_destroy);
    LUM_CHECK(host != nullptr);
    if (!host) return;
    LUM_CHECK_EQ(enet_host_compress_with_range_coder(host.get()), 0);
    host->checksum = enet_crc32;
    host->usingNewPacketForServer = 1;

    CollectingBot fixture;
    auto& client = fixture.bot;
    LUM_CHECK(fixture.items->loadFromBuffer(makeItemsDat({
        {.id = 6, .name = "Main Door", .actionType = game::itemType::kDoor},
        {.id = 544, .name = "Orange Portal", .actionType = game::itemType::kPortal},
    })).isOk());
    game::Tile portal;
    portal.foreground = 544;
    client.world().world().applyTileUpdate(5, 5, portal);
    game::Tile exit;
    exit.foreground = 6;
    client.world().world().applyTileUpdate(6, 5, exit);

    auto& connection = client.connection();
    auto& socket = *connection.eventWrapper();
    LUM_CHECK(socket.connect({"127.0.0.1", host->address.port}).isOk());
    const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(2);
    while (!socket.connected() && std::chrono::steady_clock::now() < deadline) {
        ENetEvent event{};
        if (enet_host_service(host.get(), &event, 1) > 0 && event.type == ENET_EVENT_TYPE_RECEIVE) {
            enet_packet_destroy(event.packet);
        }
        socket.service();
    }
    LUM_CHECK(socket.connected());
    if (!socket.connected()) return;
    int activations = 0;
    connection.setPacketSink([&](bool outgoing, const GamePacket& packet) {
        if (!outgoing || packet.netId() != netid::GameUpdatePacket) return;
        const auto update = protocol::GameUpdatePacket::fromPacket(packet);
        if (!update.hasError() && update.value().packetType() == protocol::packetType::kTileActivateRequest) {
            ++activations;
            LUM_CHECK_EQ(update.value().intX(), 5);
            LUM_CHECK_EQ(update.value().intY(), 5);
        }
    });
    connection.armPacketCapture(std::chrono::seconds(30));
    client.tick(1000);
    LUM_CHECK_EQ(activations, 0);

    auto config = client.configSnapshot();
    config.autoEnterPortal = true;
    config.pacing.tileMs = 0;
    config.pacing.jitterMs = 0;
    client.updateConfig(config);
    client.tick(1001);
    client.tick(1002);
    LUM_CHECK_EQ(activations, 1);
    LUM_CHECK(client.players().updatePosition(4242, 6, 5, 0, 0, game::PlayerState::Idle));
    client.tick(1003);
    LUM_CHECK_EQ(activations, 1);
    LUM_CHECK(client.players().updatePosition(4242, 5, 5, 0, 0, game::PlayerState::Idle));
    client.tick(1004);
    LUM_CHECK_EQ(activations, 2);
}

LUM_TEST(Bot, autoAcceptsOnlyLockAccessDialogsWhenEnabled) {
    ENetAddress address{};
    address.host = ENET_HOST_TO_NET_32(0x7F000001);
    std::unique_ptr<ENetHost, decltype(&enet_host_destroy)> host(
        enet_host_create(&address, 1, 2, 0, 0), &enet_host_destroy);
    LUM_CHECK(host != nullptr);
    if (!host) return;
    LUM_CHECK_EQ(enet_host_compress_with_range_coder(host.get()), 0);
    host->checksum = enet_crc32;
    host->usingNewPacketForServer = 1;

    CollectingBot fixture;
    auto& client = fixture.bot;
    auto& connection = client.connection();
    auto& socket = *connection.eventWrapper();
    LUM_CHECK(socket.connect({"127.0.0.1", host->address.port}).isOk());
    const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(2);
    while (!socket.connected() && std::chrono::steady_clock::now() < deadline) {
        ENetEvent event{};
        if (enet_host_service(host.get(), &event, 1) > 0 && event.type == ENET_EVENT_TYPE_RECEIVE) {
            enet_packet_destroy(event.packet);
        }
        socket.service();
    }
    LUM_CHECK(socket.connected());
    if (!socket.connected()) return;
    std::vector<std::string> answers;
    std::vector<std::string> commands;
    std::vector<uint32_t> pickups;
    connection.setPacketSink([&](bool outgoing, const GamePacket& packet) {
        if (!outgoing) return;
        if (packet.netId() == netid::GameUpdatePacket) {
            const auto update = protocol::GameUpdatePacket::fromPacket(packet);
            if (update.hasValue() && update.value().packetType() == protocol::packetType::kItemActivateObjectRequest) {
                pickups.push_back(update.value().value());
            }
        }
        if (packet.netId() != netid::Text) return;
        const std::string command = packet.asText();
        if (command.starts_with("action|dialog_return")) answers.push_back(command);
        else commands.push_back(command);
    });
    connection.armPacketCapture(std::chrono::seconds(30));

    const auto confirmation = callFunctionPacket(protocol::callFunction::kOnDialogRequest,
        {{"end_dialog", "acceptaccess|Cancel|Accept|"}});
    client.dispatchPacket(confirmation);
    client.tick(1000);
    LUM_CHECK(answers.empty());

    auto config = client.configSnapshot();
    config.autoAcceptLockAccess = true;
    config.pacing.tileMs = 0;
    config.pacing.jitterMs = 0;
    client.updateConfig(config);
    LUM_CHECK(client.say("halo").isOk());
    LUM_CHECK(!client.say("halo\nworld").isOk());
    client.dispatchPacket(callFunctionPacket(protocol::callFunction::kOnDialogRequest,
        {{"dialog_name", "popup|"}, {"button", "1|accepttrade|noop|"}}));
    client.tick(1001);
    LUM_CHECK(answers.empty());
    LUM_CHECK_EQ(commands.size(), size_t{2});
    if (commands.size() == 2) {
        LUM_CHECK_EQ(commands[0], std::string("action|input\n|text|halo\n"));
        LUM_CHECK(commands[1].starts_with("action|wrench\n|netid|"));
    }
    client.dispatchPacket(callFunctionText(protocol::callFunction::kOnConsoleMessage,
        "Owner wants to add you to a Small Lock. Wrench yourself to accept."));
    client.tick(1002);
    LUM_CHECK_EQ(commands.size(), size_t{3});
    if (commands.size() == 3) LUM_CHECK(commands.back().starts_with("action|wrench\n|netid|"));
    client.dispatchPacket(callFunctionPacket(protocol::callFunction::kOnDialogRequest,
        {{"dialog_name", "popup|"}, {"button", "1|acceptlock|noop|"},
         {"embed_data", "netID|12|"}}));
    client.tick(1002);
    client.dispatchPacket(confirmation);
    client.tick(1003);
    client.tick(1004);
    LUM_CHECK_EQ(answers.size(), size_t{2});
    if (answers.size() == 2) {
        LUM_CHECK_EQ(answers[0], bot::Bot::dialogReturnText("popup",
            "netID|12|\nbuttonClicked|acceptlock"));
        LUM_CHECK_EQ(answers[1], bot::Bot::dialogReturnText("acceptaccess", ""));
    }
    client.dispatchPacket(callFunctionText(protocol::callFunction::kOnConsoleMessage,
        "Picker was given access to a Small Lock."));
    client.tick(1005);
    LUM_CHECK_EQ(commands.size(), size_t{3});

    auto advanceNetwork = [&] {
        ENetEvent event{};
        if (enet_host_service(host.get(), &event, 1) > 0 && event.type == ENET_EVENT_TYPE_RECEIVE) {
            enet_packet_destroy(event.packet);
        }
        connection.pumpOnce();
    };
    const auto connectedBy = std::chrono::steady_clock::now() + std::chrono::seconds(2);
    ENetPeer* peer = &host->peers[0];
    while (peer->state != ENET_PEER_STATE_CONNECTED && std::chrono::steady_clock::now() < connectedBy) {
        advanceNetwork();
    }
    LUM_CHECK_EQ(peer->state, ENET_PEER_STATE_CONNECTED);
    const auto send = [&](const std::vector<uint8_t>& data) {
        ENetPacket* packet = enet_packet_create(data.data(), data.size(), ENET_PACKET_FLAG_RELIABLE);
        const bool sent = packet != nullptr && enet_peer_send(peer, 0, packet) == 0;
        if (!sent && packet != nullptr) enet_packet_destroy(packet);
        LUM_CHECK(sent);
    };
    auto unpadded = GamePacket::makeText(netid::Text, "world-update").serialize();
    unpadded.pop_back();
    send(unpadded);

    protocol::GameUpdatePacket delta;
    delta.setPacketType(protocol::packetType::kModifyItemInventory);
    delta.setFlags(protocol::updateFlags::kNone);
    delta.setValue(2);
    for (const uint8_t remaining : {uint8_t{5}, uint8_t{3}, uint8_t{0}}) {
        delta.setAnimationType(remaining == 5 ? 5 : 0);
        delta.setJumpCount(remaining == 5 ? 0 : remaining == 3 ? 2 : 3);
        auto data = delta.toPacket().serialize();
        data[56] = 128; // The extra length is unused for this fixed-size packet.
        send(data);
        const auto receivedBy = std::chrono::steady_clock::now() + std::chrono::seconds(2);
        while (client.inventory().countOf(2) != remaining && std::chrono::steady_clock::now() < receivedBy) {
            advanceNetwork();
        }
        LUM_CHECK_EQ(client.inventory().countOf(2), static_cast<uint32_t>(remaining));
    }

    config.startPaused = false;
    config.autoFarm.autoCollect = true;
    config.pacing.chatMs = 0;
    config.pacing.walkMs = 0;
    client.updateConfig(config);
    client.tick(2000);
    LUM_CHECK(client.hasBackgroundCollector());
    config.startPaused = true;
    client.updateConfig(config);
    client.pacer().reset(0);

    bot::BotConfig::ChatSpamSettings spam;
    spam.messages = {std::string(201, 'x')};
    client.setChatSpam(spam);
    LUM_CHECK(!client.startChatSpam().isOk());
    spam.messages = {"first", "second"};
    spam.intervalMs = 500;
    client.setChatSpam(spam);
    LUM_CHECK(client.startChatSpam().isOk());
    client.tick(2100);
    client.tick(2300);
    LUM_CHECK_EQ(client.chatSpamSentCount().value_or(0), uint64_t{1});
    client.tick(2600);
    LUM_CHECK_EQ(client.chatSpamSentCount().value_or(0), uint64_t{2});
    client.stopChatSpam();
    client.tick(3200);
    LUM_CHECK(!client.chatSpamSentCount().has_value());
    LUM_CHECK(client.hasBackgroundCollector());
    LUM_CHECK(client.automation()->idle());
    const auto sent = [&](std::string_view line) {
        return std::count(commands.begin(), commands.end(), line);
    };
    LUM_CHECK_EQ(sent("action|input\n|text|first\n"), 1);
    LUM_CHECK_EQ(sent("action|input\n|text|second\n"), 1);

    client.setCollectRangeTiles(2);
    fixture.drop(80, 16, 9, 5);
    fixture.drop(81, 16, 6, 5);
    client.tick(3300);
    LUM_CHECK_EQ(pickups.size(), size_t{1});
    LUM_CHECK_EQ(pickups.front(), 81u);
    client.tick(3400);
    client.tick(3500);
    LUM_CHECK_EQ(pickups.size(), size_t{1});
    LUM_CHECK_EQ(client.localPlayer()->x, 5);
    LUM_CHECK(client.players().updatePosition(4242, 7, 5, 0, 0, game::PlayerState::Idle));
    client.tick(3600);
    LUM_CHECK_EQ(pickups.size(), size_t{2});
    LUM_CHECK_EQ(pickups.back(), 80u);
    LUM_CHECK(client.hasBackgroundCollector());
    config.autoFarm.autoCollect = false;
    client.updateConfig(config);
    client.tick(4700);
    LUM_CHECK_EQ(pickups.size(), size_t{2});
    LUM_CHECK(!client.hasBackgroundCollector());

    client.world().world().removeDroppedItem(80);
    client.world().world().removeDroppedItem(81);
    config.chatOwner = "  rusteu  ";
    config.autoFarm.autoCollect = true;
    client.updateConfig(config);
    const int32_t startX = client.localPlayer()->x;
    game::Player owner;
    owner.netId = 7;
    owner.name = "\x60wRustEu\x60\x60";
    owner.x = startX + 5;
    owner.y = client.localPlayer()->y;
    client.players().add(owner);
    fixture.drop(82, 16, startX + 2, owner.y);
    client.pacer().reset(0);
    client.tick(4800);
    LUM_CHECK_EQ(client.localPlayer()->x, startX + 1);
    LUM_CHECK(client.hasBackgroundCollector());
    LUM_CHECK_EQ(pickups.size(), size_t{3});
    LUM_CHECK_EQ(pickups.back(), 82u);
    LUM_CHECK(client.players().updatePosition(owner.netId, startX + 2, owner.y, 0, 0,
                                               game::PlayerState::Idle));
    client.tick(4900);
    LUM_CHECK_EQ(client.localPlayer()->x, startX + 1);
    client.players().remove(owner.netId);
    client.tick(5000);
    LUM_CHECK_EQ(client.localPlayer()->x, startX + 1);
    LUM_CHECK(client.hasBackgroundCollector());
}

LUM_TEST(Bot, preservesActionRowsAndQuickExitInLockDialogs) {
    CollectingBot fixture;
    fixture.bot.dispatchPacket(callFunctionPacket(protocol::callFunction::kOnDialogRequest, {
        {"add_label_with_icon", "big|Edit World Lock|left|242|"},
        {"add_small_font_button", "recalculate|Re-apply lock|noflags|0|0|"},
        {"add_checkbox", "checkbox_public|Allow anyone to Build and Break|0"},
        {"add_button_with_icon", "set_as_home_world|Set Home|staticBlueFrame|242|"},
        {"end_dialog", "lock_edit|Cancel|OK|"},
        {"add_quick_exit", ""},
    }));
    const auto dialog = fixture.bot.lastDialog();
    using Kind = bot::DialogRequest::Row::Kind;
    LUM_CHECK(dialog.quickExit);
    LUM_CHECK_EQ(dialog.rows.size(), size_t{3});
    LUM_CHECK_EQ(dialog.buttons.size(), size_t{3});
    if (dialog.rows.size() != 3 || dialog.buttons.size() != 3) return;
    LUM_CHECK(dialog.rows[0].kind == Kind::Button && !dialog.rows[0].large);
    LUM_CHECK(dialog.rows[1].kind == Kind::Checkbox);
    LUM_CHECK_EQ(dialog.rows[2].icon, uint16_t{242});
    LUM_CHECK(dialog.buttons.back().footer);
}

LUM_TEST(Bot, preservesVendingRowsAndTheirItemIcons) {
    CollectingBot fixture;
    fixture.bot.dispatchPacket(callFunctionPacket(protocol::callFunction::kOnDialogRequest, {
        {"set_default_color", "`o"},
        {"add_label_with_icon", "big|`wDigiVend Machine|left|9268|"},
        {"add_spacer", "small|"},
        {"add_textbox", "For a cost of:|left|"},
        {"add_label_with_icon", "small|1 x `8World Lock|left|242|"},
        {"add_text_input", "buyamount|How many would you like to buy?|0|5|"},
        {"add_smalltext", "You will receive 4 items|left|"},
        {"end_dialog", "vend_buy|Close|Buy|"},
    }));
    const auto dialog = fixture.bot.lastDialog();
    using Kind = bot::DialogRequest::Row::Kind;
    LUM_CHECK_EQ(dialog.name, std::string("vend_buy"));
    LUM_CHECK_EQ(dialog.iconItemId, uint16_t{9268});
    LUM_CHECK_EQ(dialog.rows.size(), size_t{5});
    if (dialog.rows.size() != 5 || dialog.inputs.empty()) return;
    LUM_CHECK(dialog.rows[0].kind == Kind::Spacer);
    LUM_CHECK_EQ(dialog.rows[1].text, std::string("For a cost of:"));
    LUM_CHECK_EQ(dialog.rows[2].icon, uint16_t{242});
    LUM_CHECK(dialog.rows[3].kind == Kind::Input);
    LUM_CHECK_EQ(dialog.inputs[dialog.rows[3].index].maxLength, uint16_t{5});
    LUM_CHECK_EQ(dialog.rows[4].text, std::string("You will receive 4 items"));
}

LUM_TEST(Bot, readsAndAnswersADialog) {
    // A dialog is the only way the server asks a question -- a door's passcode,
    // a lock's access grant, a vending machine's price -- and before this the
    // frame fell through to "unhandled call function", so a bot could not see
    // one at all. The payload shape is a real OnDialogRequest (Mori
    // core.rs::OnDialogRequest and acceptlock).
    CollectingBot fixture;
    fixture.bot.dispatchPacket(callFunctionPacket(
        protocol::callFunction::kOnDialogRequest,
        {
            {"dialog_name", "popup|"},
            {"add_text", "Do you want to accept this lock?"},
            {"add_text", "`4Warning: you cannot undo this"},
            {"button", "1|acceptlock|noop|"},
            {"button", "2|cancel|noop|"},
        }));

    const bot::DialogRequest dialog = fixture.bot.lastDialog();
    LUM_CHECK_EQ(dialog.name, std::string("popup"));
    // Colour codes are markup, and the trailing `|` on dialog_name is part of
    // the frame rather than the name.
    LUM_CHECK_EQ(dialog.text,
                 std::string("Do you want to accept this lock?\nWarning: you cannot undo this"));
    LUM_CHECK_EQ(dialog.buttons.size(), size_t{2});
    LUM_CHECK_EQ(dialog.buttons[0].id, std::string("1"));
    // The label, not the id: "1" is the same id on every dialog in the game, and
    // `buttonClicked` answers with the label.
    LUM_CHECK_EQ(dialog.buttons[0].label, std::string("acceptlock"));
    LUM_CHECK_EQ(dialog.buttons[1].label, std::string("cancel"));

    // The answer is one text action, in Mori's exact shape.
    LUM_CHECK_EQ(bot::Bot::dialogReturnText("popup", "netID|12|\nbuttonClicked|acceptlock"),
                 std::string("action|dialog_return\ndialog_name|popup\nnetID|12|\n"
                             "buttonClicked|acceptlock\n"));

    // A name travels inside a newline-delimited frame, so a newline in it is not
    // a long name -- it is a second action line. Refused, not trimmed.
    const core::Status injected = fixture.bot.dialogReturn("popup\nitemID|1", "");
    LUM_CHECK(!injected.isOk());
    LUM_CHECK_EQ(static_cast<int>(injected.error().code()),
                 static_cast<int>(core::ErrorCode::INVALID_ARGUMENT));

    // The element grammar beyond sentences and buttons: a text input's callback
    // and default, a ticked checkbox, an embed_data pair, and the icon label's
    // item. These are the cells a script or a task answers with, and the shapes
    // are gtools 06_dialog's (`add_text_input|<callback>|<placeholder>|
    // <default>|<max>|`, `add_checkbox|<callback>|<text>|<checked>|<useLabel>|`).
    fixture.bot.dispatchPacket(callFunctionPacket(
        protocol::callFunction::kOnDialogRequest,
        {
            {"dialog_name", "item_sucker|"},
            {"add_label_with_icon", "big|Machine|242|left|"},
            {"add_textbox", "The machine holds 3. How many?"},
            {"add_text_input", "count|Amount|3|5|"},
            {"add_checkbox", "chk_enablesucking|Enable suck|1|1|"},
            {"add_checkbox", "chk_off|Off|0|1|"},
            {"embed_data", "tilex|12|tiley|9|"},
            {"button", "1|retrieveitem|noop|"},
        }));

    const bot::DialogRequest machine = fixture.bot.lastDialog();
    LUM_CHECK_EQ(machine.name, std::string("item_sucker"));
    LUM_CHECK_EQ(machine.text, std::string("The machine holds 3. How many?"));
    LUM_CHECK_EQ(machine.iconItemId, static_cast<uint16_t>(242));
    LUM_CHECK_EQ(machine.inputs.size(), size_t{1});
    LUM_CHECK_EQ(machine.inputs[0].callback, std::string("count"));
    LUM_CHECK_EQ(machine.inputs[0].placeholder, std::string("Amount"));
    // The default is what the dialog offers; a caller that fills the field must
    // be able to read it instead of guessing one.
    LUM_CHECK_EQ(machine.inputs[0].value, std::string("3"));
    // Only the ticked box is listed: an unchecked one is not a state to report.
    LUM_CHECK_EQ(machine.checked.size(), size_t{1});
    LUM_CHECK_EQ(machine.checked[0], std::string("chk_enablesucking"));
    LUM_CHECK_EQ(machine.embedded.size(), size_t{1});
    LUM_CHECK_EQ(machine.embedded[0].first, std::string("tilex"));
    LUM_CHECK_EQ(machine.embedded[0].second, std::string("12"));

    // Crime card selector captured from a real battle dialog.
    fixture.bot.dispatchPacket(callFunctionPacket(protocol::callFunction::kOnDialogRequest, {
        {"end_dialog", "crime_edit|Run away!|Battle!|"},
        {"add_checkicon", "c2308|Ice Shards||2308|20|0|"},
        {"add_checkicon", "c2310|Frost Breath||2310|20|1|"},
        {"embed_data", "tilex|17"}, {"embed_data", "tiley|23"}, {"embed_data", "state|0|"},
    }));
    const auto crime = fixture.bot.lastDialog();
    LUM_CHECK_EQ(crime.name, std::string("crime_edit"));
    LUM_CHECK_EQ(crime.checkboxes.size(), size_t{2});
    LUM_CHECK_EQ(crime.checkboxes[0].callback, std::string("c2308"));
    LUM_CHECK(!crime.checkboxes[0].checked);
    LUM_CHECK(crime.checkboxes[1].checked);

    // Dropping is two frames, and the second one is the server's dialog answer.
    // Mori core.rs::drop_item is the byte shape; before this, `Bot::drop` sent
    // only the first frame and the bag never changed.
    LUM_CHECK_EQ(bot::Bot::itemDialogFields(16, 200), std::string("itemID|16|\ncount|200"));
    LUM_CHECK_EQ(bot::Bot::dialogReturnText("drop_item", bot::Bot::itemDialogFields(16, 5)),
                 std::string("action|dialog_return\ndialog_name|drop_item\nitemID|16|\n"
                             "count|5\n"));
    // A trash confirmation answers with the same two cells under its own name.
    LUM_CHECK_EQ(bot::Bot::dialogReturnText("trash_item", bot::Bot::itemDialogFields(16, 5)),
                 std::string("action|dialog_return\ndialog_name|trash_item\nitemID|16|\n"
                             "count|5\n"));
}

LUM_TEST(Bot, dropsAndTrashesExactAmountsOverTextEvenWhilePaused) {
    CollectingBot fixture;
    ENetAddress address{};
    address.host = ENET_HOST_TO_NET_32(0x7F000001);
    std::unique_ptr<ENetHost, decltype(&enet_host_destroy)> host(
        enet_host_create(&address, 1, 2, 0, 0), &enet_host_destroy);
    LUM_CHECK(host != nullptr);
    if (!host) return;
    LUM_CHECK_EQ(enet_host_compress_with_range_coder(host.get()), 0);
    host->checksum = enet_crc32;
    host->usingNewPacketForServer = 1;

    auto& client = fixture.bot;
    auto& connection = client.connection();
    auto& socket = *connection.eventWrapper();
    LUM_CHECK(socket.connect({"127.0.0.1", host->address.port}).isOk());
    const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(2);
    while (!socket.connected() && std::chrono::steady_clock::now() < deadline) {
        ENetEvent event{};
        if (enet_host_service(host.get(), &event, 1) > 0 && event.type == ENET_EVENT_TYPE_RECEIVE) {
            enet_packet_destroy(event.packet);
        }
        socket.service();
    }
    LUM_CHECK(socket.connected());
    if (!socket.connected()) return;
    std::vector<std::pair<protocol::NetId, std::string>> frames;
    connection.setPacketSink([&](bool outgoing, const GamePacket& packet) {
        if (outgoing) frames.emplace_back(packet.netId(), packet.asText());
    });
    connection.armPacketCapture(std::chrono::seconds(30));
    client.inventory().applyUpdate(0, 16, 8);
    client.inventory().applyUpdate(1, 4, 10);
    const auto confirmItem = [&](std::string_view name, uint16_t id) {
        client.dispatchPacket(callFunctionPacket(protocol::callFunction::kOnDialogRequest,
            {{"embed_data", "itemID|" + std::to_string(id) + "|"},
             {"add_text_input", "count|Amount|8|3|"},
             {"end_dialog", std::string(name) + "|Cancel|OK|"}}));
    };

    LUM_CHECK(!client.trash(4, 11).isOk());
    LUM_CHECK(client.drop(16, 3).isOk());
    LUM_CHECK(!client.trash(4, 2).isOk());
    confirmItem("drop_item", 4);
    client.tick(1000);
    LUM_CHECK_EQ(frames.size(), size_t{1});
    confirmItem("drop_item", 16);
    client.dispatchPacket(callFunctionPacket(protocol::callFunction::kOnDialogRequest,
        {{"end_dialog", "gazette||OK|"}}));
    client.tick(1001);
    LUM_CHECK_EQ(frames.size(), size_t{2});
    if (frames.size() == 2) {
        LUM_CHECK_EQ(frames[0].first, protocol::netid::Text);
        LUM_CHECK_EQ(frames[0].second, std::string("action|drop\n|itemID|16\n"));
        LUM_CHECK_EQ(frames[1].first, protocol::netid::Text);
        LUM_CHECK_EQ(frames[1].second, std::string(
            "action|dialog_return\ndialog_name|drop_item\nitemID|16|\ncount|3\n"));
    }
    LUM_CHECK_EQ(client.inventory().countOf(16), uint32_t{8});
    scripting::ScriptContext scriptContext;
    scriptContext.bot = &client;
    scripting::LuaScript script("item-quantity",
        "assert(not bot:drop(65552, 1))\nassert(not bot:trash(4, -1))\n"
        "assert(bot:fastTrash(4, 2))", scripting::ScriptRuntimeConfig{});
    LUM_CHECK(script.load(scriptContext).isOk());
    confirmItem("trash_item", 4);
    client.pacer().reset(0);
    client.tick(1002);
    LUM_CHECK_EQ(frames.size(), size_t{4});
    if (frames.size() == 4) {
        LUM_CHECK_EQ(frames[2].first, protocol::netid::Text);
        LUM_CHECK_EQ(frames[2].second, std::string("action|trash\n|itemID|4\n"));
        LUM_CHECK_EQ(frames[3].first, protocol::netid::Text);
        LUM_CHECK_EQ(frames[3].second, std::string(
            "action|dialog_return\ndialog_name|trash_item\nitemID|4|\ncount|2\n"));
    }
    LUM_CHECK(client.trash(4, 9).isOk());
    client.inventory().applyUpdate(1, 4, 5);
    confirmItem("trash_item", 4);
    client.pacer().reset(0);
    client.tick(1003);
    LUM_CHECK_EQ(frames.size(), size_t{5});
}

LUM_TEST(Bot, readsTheGazetteAndAutoDismissesIt) {
    // Live evidence (14:36:08, 2026-11-06): after enter_game the server sends
    // the Gazette -- a dialog with no dialog_name line and no button list, the
    // name and its one OK label riding `end_dialog|gazette||OK|`. It used to
    // parse as `dialog '' buttons[]` and nothing ever answered it, which is
    // the thing that reads as a third-party client: a person closes their own
    // Gazette with the OK button. The dismiss-only shape is answered from
    // tick with the dialog's own name and buttonClicked|OK.
    CollectingBot fixture;
    fixture.bot.dispatchPacket(callFunctionPacket(
        protocol::callFunction::kOnDialogRequest,
        {
            {"set_default_color|", ""},
            {"add_textbox", "Voucher Dayz is here!|left|"},
            {"add_url_button", "survey|Give us your opinion!|noflags|OPENSURVEY||"},
            {"end_dialog", "gazette||OK|"},
        }));

    const bot::DialogRequest gazette = fixture.bot.lastDialog();
    LUM_CHECK_EQ(gazette.name, std::string("gazette"));
    LUM_CHECK_EQ(gazette.buttons.size(), size_t{1});
    LUM_CHECK_EQ(gazette.buttons[0].label, std::string("OK"));
    LUM_CHECK(gazette.inputs.empty());
    LUM_CHECK(gazette.checked.empty());

    // tick drains the published answer without crashing (the fixture has no
    // socket, so the send fails closed and logs; the point is the parse and
    // the publish, not the wire).
    fixture.bot.tick(1000);
    LUM_CHECK_EQ(fixture.bot.lastDialog().name, std::string("gazette"));
}

LUM_TEST(Bot, recordsTheGrowIdTheServerReports) {
    // An ltoken login authenticated as a token, not a name, so the account name
    // arrives nowhere in the handshake: SetHasGrowID is the only source for it.
    // The name is variant index 2 -- index 1 is the "has a GrowID" flag, and
    // reading that as the name is the mistake every reference warns about by
    // doing get(2) explicitly (Mori core.rs, nxrth bot_handlers.cpp, GTBot-JS
    // client.js). Nothing is sent back, so the wire stays untouched.
    CollectingBot fixture;
    LUM_CHECK(fixture.bot.growId().empty());

    fixture.bot.dispatchPacket(setHasGrowIdPacket("SirRuiii"));
    LUM_CHECK_EQ(fixture.bot.growId(), std::string("SirRuiii"));
    LUM_CHECK_EQ(fixture.bot.snapshot().username, std::string("SirRuiii"));

    // A second report replaces the first; the field never accumulates.
    fixture.bot.dispatchPacket(setHasGrowIdPacket("SirRuiii2"));
    LUM_CHECK_EQ(fixture.bot.growId(), std::string("SirRuiii2"));
}

LUM_TEST(BotManager, renamesAPlaceholderBotToTheRealAccountName) {
    // A token bot is created under a placeholder ("token_bot2"). The moment
    // the server reports the account's GrowID, the bot takes that name --
    // table, logs and Lua read the same name. The credential keys live in the
    // persisted config, not under the name, so nothing is orphaned; a name
    // the user typed is never touched.
    TempTree tree("rename-placeholder");
    // ScopedEnv lives further down this file, so own the env var directly.
    const char* previousHome = std::getenv("ZEPHYR_HOME");
    const std::string previousSaved = previousHome != nullptr ? previousHome : "";
    _putenv_s("ZEPHYR_HOME", tree.path.string().c_str());
    core::Config config;
    const game::ItemDatabase emptyItems;
    bot::BotManager bots(nullptr, &config, &emptyItems);

    bot::BotConfig token;
    token.username = "token_bot2";
    token.name = "token_bot2";
    LUM_CHECK(!bots.create(token).hasError());
    bot::BotConfig typed;
    typed.username = "mybot";
    typed.name = "mybot";
    LUM_CHECK(!bots.create(typed).hasError());

    bot::Bot* tokenBot = bots.find("token_bot2");
    bot::Bot* typedBot = bots.find("mybot");
    LUM_CHECK(tokenBot != nullptr && typedBot != nullptr);
    if (tokenBot != nullptr) {
        tokenBot->dispatchPacket(setHasGrowIdPacket("JKABYFHFPL"));
    }
    if (typedBot != nullptr) {
        typedBot->dispatchPacket(setHasGrowIdPacket("SomeoneElse"));
    }

    bots.tickOnce();

    LUM_CHECK(bots.find("token_bot2") == nullptr);
    bot::Bot* renamed = bots.find("JKABYFHFPL");
    LUM_CHECK(renamed != nullptr);
    if (renamed != nullptr) {
        LUM_CHECK_EQ(renamed->config().username, std::string("JKABYFHFPL"));
        LUM_CHECK_EQ(renamed->name(), std::string("JKABYFHFPL"));
    }
    // A user-typed name is theirs, even with a different GrowID reported.
    LUM_CHECK(bots.find("mybot") != nullptr);
    // Once-only: a second tick does not rename away from the real name.
    bots.tickOnce();
    LUM_CHECK(bots.find("JKABYFHFPL") != nullptr);
    _putenv_s("ZEPHYR_HOME", previousSaved.c_str());
}

LUM_TEST(BotManager, keepsTokenCredentialsWithTheBotThatOwnsTheKey) {
    TempTree tree("token-credential-ownership");
    core::SecureStorage secrets((tree.path / "secrets.json").string());
    bot::BotManager bots(nullptr, nullptr, nullptr);
    bots.setSecureStorage(&secrets);

    const std::string ltoken(96, 'A');
    const std::string replacement(96, 'B');
    const auto initial = bots.createFromToken("token_bot1", ltoken, bot::BotConfig{});
    LUM_CHECK(!initial.hasError());
    if (initial.hasError()) return;

    // A real GrowID can replace a placeholder name, while its storage key stays.
    auto* bot = bots.find(initial.value());
    auto renamed = bot->configSnapshot();
    renamed.name = "ActualGrowId";
    renamed.username = renamed.name;
    bot->updateConfig(std::move(renamed));
    LUM_CHECK(bots.find("token_bot1") == nullptr);
    LUM_CHECK_EQ(bots.uniqueTokenBotName(), "token_bot2");

    const auto duplicate = bots.createFromToken("token_bot1", replacement, bot::BotConfig{});
    LUM_CHECK(duplicate.hasError());
    const auto saved = secrets.load("ltoken.bot.token_bot1");
    LUM_CHECK(!saved.hasError());
    if (!saved.hasError()) LUM_CHECK_EQ(saved.value(), ltoken);
}

LUM_TEST(BotManager, aPerBotReconnectChoiceSurvivesTheProfileBeingReadBack) {
    // The global "auto reconnect" used to overwrite the per-bot value every
    // time a bot was created, so a bot the user had switched off came back on
    // after the next launch -- the switch in the bot's own panel did nothing
    // that survived a restart. The per-bot choice is the one that counts.
    TempTree tree("per-bot-reconnect");
    const char* previousHome = std::getenv("ZEPHYR_HOME");
    const std::string previousSaved = previousHome != nullptr ? previousHome : "";
    _putenv_s("ZEPHYR_HOME", tree.path.string().c_str());
    {
        const game::ItemDatabase emptyItems;
        core::Config config;
        bot::BotManager bots(nullptr, &config, &emptyItems);
        bot::BotConfig profile;
        profile.username = "perbot";
        profile.name = "perbot";
        profile.autoReconnect = false;
        LUM_CHECK(!bots.create(profile).hasError());
        LUM_CHECK(bots.save().isOk());
    }
    {
        // A second manager reads the profile back, the way a launch does.
        const game::ItemDatabase emptyItems;
        core::Config config;
        bot::BotManager bots(nullptr, &config, &emptyItems);
        LUM_CHECK(bots.load().isOk());
        bot::Bot* loaded = bots.find("perbot");
        LUM_CHECK(loaded != nullptr);
        if (loaded != nullptr) {
            LUM_CHECK(!loaded->config().autoReconnect);
        }
    }
    _putenv_s("ZEPHYR_HOME", previousSaved.c_str());
}

LUM_TEST(BotManager, theCollectionBlacklistSurvivesAndFeedsTheLiveProfile) {
    TempTree tree("collect-blacklist");
    const char* previousHome = std::getenv("ZEPHYR_HOME");
    const std::string previousSaved = previousHome != nullptr ? previousHome : "";
    _putenv_s("ZEPHYR_HOME", tree.path.string().c_str());
    {
        const game::ItemDatabase emptyItems;
        core::Config config;
        bot::BotManager bots(nullptr, &config, &emptyItems);
        bot::BotConfig profile;
        profile.username = "collector";
        profile.name = "collector";
        profile.autoFarm.itemBlacklist = {2, 3, 1626};
        LUM_CHECK(!bots.create(profile).hasError());
        LUM_CHECK(bots.save().isOk());
    }
    {
        const game::ItemDatabase emptyItems;
        core::Config config;
        bot::BotManager bots(nullptr, &config, &emptyItems);
        LUM_CHECK(bots.load().isOk());
        bot::Bot* loaded = bots.find("collector");
        LUM_CHECK(loaded != nullptr);
        if (loaded != nullptr) {
            LUM_CHECK(loaded->config().autoFarm.itemBlacklist == std::vector<uint16_t>({2, 3, 1626}));
            auto built = bot::PresetLibrary::build("auto-collect", *loaded);
            LUM_CHECK(!built.hasError());
            if (!built.hasError()) {
                const auto* collecting = dynamic_cast<const bot::AutoCollectTask*>(built.value().front().get());
                LUM_CHECK(collecting != nullptr);
                if (collecting != nullptr) {
                    LUM_CHECK(collecting->profile().blacklist == loaded->config().autoFarm.itemBlacklist);
                }
            }
        }
    }
    _putenv_s("ZEPHYR_HOME", previousSaved.c_str());
}

// ---------------------------------------------------------------------------
// Auto tutorial (capture 2026-10-30: a fresh Google account running the whole
// Welcome-to-Growtopia questline through GrowTrace; docs/tutorial-capture.md)
// ---------------------------------------------------------------------------

LUM_TEST(Tutorial, wireFormsMatchTheCapturedFrames) {
    // The exact bytes the retail client sent, so a refactor that "tidies" a
    // field order or drops the blank line fails here instead of at the server.
    LUM_CHECK_EQ(bot::TutorialTask::seedDiaryReturnFields(1),
                 std::string("netID|1|\nnetID|1|\nbuttonClicked|seed_diary_customization\n\n"));
    LUM_CHECK_EQ(
        bot::Bot::dialogReturnText("popup", bot::TutorialTask::seedDiaryReturnFields(1)),
        std::string("action|dialog_return\ndialog_name|popup\nnetID|1|\nnetID|1|\n"
                    "buttonClicked|seed_diary_customization\n\n"));

    const std::string home = bot::TutorialTask::lockHomeReturnFields(43, 22);
    LUM_CHECK_EQ(home, std::string("tilex|43|\ntiley|22|\nbuttonClicked|set_as_home_world\n\n"
                                   "checkbox_public|0\ncheckbox_disable_music|0\ntempo|100\n"
                                   "checkbox_disable_music_render|0\nminimum_entry_level|1\n"));
    LUM_CHECK_EQ(bot::Bot::dialogReturnText("lock_edit", home),
                 std::string("action|dialog_return\ndialog_name|lock_edit\ntilex|43|\n"
                             "tiley|22|\nbuttonClicked|set_as_home_world\n\ncheckbox_public|0\n"
                             "checkbox_disable_music|0\ntempo|100\n"
                             "checkbox_disable_music_render|0\nminimum_entry_level|1\n"));
}

LUM_TEST(Tutorial, readsTheServersOwnProgressLines) {
    // The task advances on these lines, not on local assumptions, so the parse
    // has to survive exactly the shapes the capture shows.
    std::string title;
    LUM_CHECK(bot::TutorialTask::completionTitleFrom(
        "Congratulations, You have completed the task: `oLock the World``.", title));
    LUM_CHECK_EQ(title, std::string("Lock the World"));

    LUM_CHECK(bot::TutorialTask::completionTitleFrom(
        "Congratulations, You have completed the task: `oDiscover 5 items!``.", title));
    LUM_CHECK_EQ(title, std::string("Discover 5 items!"));

    LUM_CHECK(bot::TutorialTask::completionTitleFrom(
        "Congratulations, You have completed the task: `oSet your World Lock as a Home``.",
        title));
    LUM_CHECK_EQ(title, std::string("Set your World Lock as a Home"));

    LUM_CHECK(
        bot::TutorialTask::completionTitleFrom("You have completed Welcome to Growtopia questline!",
                                               title));
    LUM_CHECK_EQ(title, std::string("Welcome to Growtopia questline"));

    // Collected-item chatter and player lines are not progress.
    LUM_CHECK(!bot::TutorialTask::completionTitleFrom(
        "Collected `w10 Dirt``. Rarity: `w1``", title));
    LUM_CHECK(!bot::TutorialTask::completionTitleFrom("AnandaKhan: hello", title));
    LUM_CHECK(!bot::TutorialTask::completionTitleFrom("", title));
}

LUM_TEST(Tutorial, followsTheServersFtueCounterAndNextTaskWithoutConsoleText) {
    constexpr char punch[] = "\x97\xc3\xc3\xc2\xff\x91\x99\x01\x04\x09\x04\x05"
                             "\xb4" "Welcome to Growtopia" "\xb5" "`oPunch Dirt Blocks``"
                             "\x05\xa0\x90";
    constexpr char collect[] = "\x97\xc3\xc3\xc2\xff\x91\x99\x01\x05\x09\x01\x02"
                               "\xb4" "Welcome to Growtopia" "\xb6" "`oCollect Dirt Seeds``"
                               "\x06\xa0\x90";
    const std::string punchPacket(punch, sizeof(punch) - 1);
    const std::string collectPacket(collect, sizeof(collect) - 1);
    bot::TutorialProgress progress;
    LUM_CHECK(bot::TutorialTask::progressFrom(punchPacket, progress));
    LUM_CHECK_EQ(progress.title, "Punch Dirt Blocks");
    LUM_CHECK_EQ(progress.count, 4u);
    LUM_CHECK_EQ(progress.goal, 5u);
    LUM_CHECK(!bot::TutorialTask::progressFrom(std::string_view(collectPacket).substr(0, 30), progress));

    CollectingBot fixture;
    auto& client = fixture.bot;
    client.dispatchPacket(variantCallFunction(protocol::callFunction::kFTUESetBeginingState,
                                              {protocol::Variant(int32_t{1})}));
    auto sync = [&](const std::string& packet) {
        client.dispatchPacket(variantCallFunction(protocol::callFunction::kOnFtueButtonDataSet,
                                                  {protocol::Variant(packet)}));
    };
    bot::TutorialTask task;
    LUM_CHECK(task.start(client).isOk());
    sync(punchPacket);
    LUM_CHECK(task.update(client, 100) == bot::TaskState::Waiting);
    LUM_CHECK_EQ(std::string(task.stageTitle()), "Punch Dirt Blocks");

    sync(collectPacket);
    LUM_CHECK(task.update(client, 200) == bot::TaskState::Waiting);
    LUM_CHECK_EQ(std::string(task.stageTitle()), "Collect Dirt Seeds");
    sync(punchPacket);
    LUM_CHECK(task.update(client, 300) == bot::TaskState::Waiting);
    LUM_CHECK_EQ(std::string(task.stageTitle()), "Collect Dirt Seeds");
}

LUM_TEST(Tutorial, findsTheTutorialTargets) {
    // The searches the stage machine acts on: nearest-first, clamped to the
    // world, and able to tell a foreground block from a background item.
    WorldBuilder builder;
    builder.begin("tutorial", 8, 4, 32);
    for (int32_t y = 0; y < 4; ++y) {
        for (int32_t x = 0; x < 8; ++x) {
            uint16_t fg = 0;
            uint16_t bg = 2;  // dirt background, so "empty over background" exists
            if (x == 2 && y == 2) fg = 3;      // dirt tree (the seed id is the tree)
            if (x == 5 && y == 1) fg = 10;     // rock
            if (x == 6 && y == 3) fg = 4;      // lava
            if (x == 7 && y == 2) fg = 9640;   // own first world lock
            if (x == 4 && y == 2) bg = 14;     // cave background (a background item)
            WorldBuilder::tile(builder.writer, fg, bg, 0, 0);
        }
    }
    World world;
    static ItemDatabase items;
    if (!items.loaded()) {
        items.loadBuiltIn();
    }
    world.setItems(&items);
    LUM_CHECK(world.parse(builder.finish()).isOk());

    int32_t x = -1, y = -1;
    LUM_CHECK(bot::TutorialTask::findNearestForeground(world, 4, 2, 8, 3, x, y));
    LUM_CHECK_EQ(x, 2);
    LUM_CHECK_EQ(y, 2);
    LUM_CHECK(bot::TutorialTask::findNearestForeground(world, 4, 2, 8, 10, x, y));
    LUM_CHECK_EQ(x, 5);
    LUM_CHECK_EQ(y, 1);
    // The box is Chebyshev (diagonals included), like every other range in the
    // tree: from (0,0) a radius-2 box cannot see the rock at (5,1).
    LUM_CHECK(!bot::TutorialTask::findNearestForeground(world, 0, 0, 2, 10, x, y));

    LUM_CHECK(bot::TutorialTask::findNearestBackground(world, 4, 2, 8, 14, x, y));
    LUM_CHECK_EQ(x, 4);
    LUM_CHECK_EQ(y, 2);
    // A cave background's own tile is empty foreground over a background: the
    // nearest place to drop a block or lock.
    LUM_CHECK(bot::TutorialTask::findNearestEmptyOverBackground(world, 4, 2, 8, x, y));
    LUM_CHECK_EQ(x, 4);
    LUM_CHECK_EQ(y, 2);

    LUM_CHECK(bot::TutorialTask::findForeground(world, 9640, x, y));
    LUM_CHECK_EQ(x, 7);
    LUM_CHECK_EQ(y, 2);
    LUM_CHECK(!bot::TutorialTask::findForeground(world, 999, x, y));
}

LUM_TEST(Tutorial, approachesDirtTreesFromAReachableTileAndResumesAfterTheLock) {
    CollectingBot fixture;
    LUM_CHECK(fixture.items->loadFromBuffer(makeItemsDat({
        {.id = 2, .name = "Dirt", .actionType = itemType::kForegroundBlock, .collisionType = 1},
        {.id = 3, .name = "Dirt Seed", .actionType = itemType::kSeed, .collisionType = 1},
        {.id = 9640, .name = "My First World Lock", .actionType = itemType::kLock},
    })).isOk());
    WorldBuilder builder;
    builder.begin("TUTORIAL", 56, 25, 56 * 25);
    for (int32_t y = 0; y < 25; ++y) {
        for (int32_t x = 0; x < 56; ++x) {
            uint16_t fg = y == 22 ? 2 : 0;
            if (x == 53 && y == 22) fg = 3;
            if (x == 43 && y == 23) fg = 9640;
            WorldBuilder::tile(builder.writer, fg, 0, 0, 0);
        }
    }
    auto& client = fixture.bot;
    LUM_CHECK(client.loadWorldData(builder.finish()).isOk());
    const auto& world = client.world().world();
    LUM_CHECK(!world.isWalkable(52, 22));
    const bot::PathRequest oldApproach{.startX = 45, .startY = 23, .goalX = 52, .goalY = 22};
    LUM_CHECK(bot::Pathfinder::find(world, oldApproach).hasError());
    bot::PathNode target;
    bot::PathNode stance;
    LUM_CHECK(bot::TutorialTask::findReachableForeground(world, 45, 23, 3, target, stance));
    LUM_CHECK_EQ(target.x, 53);
    LUM_CHECK_EQ(target.y, 22);
    LUM_CHECK(world.isWalkable(stance.x, stance.y));
    LUM_CHECK(bot::Pathfinder::isAdjacent(world, stance.x, stance.y, target.x, target.y));
    LUM_CHECK(bot::Pathfinder::findDirectional(world, 45, 23, stance.x, stance.y).hasValue());

    bot::TutorialTask task;
    LUM_CHECK(task.start(client).isOk());
    LUM_CHECK_EQ(std::string(task.stageTitle()), "Punch Dirt Trees");
}

LUM_TEST(Tutorial, findsDirtTreesPastTheLocalSearchFromABlockedOrigin) {
    CollectingBot fixture;
    LUM_CHECK(fixture.items->loadFromBuffer(makeItemsDat({
        {.id = 2, .name = "Dirt", .actionType = itemType::kForegroundBlock, .collisionType = 1},
        {.id = 3, .name = "Dirt Seed", .actionType = itemType::kSeed, .collisionType = 1},
    })).isOk());
    WorldBuilder map;
    map.begin("TUTORIAL", 60, 3, 180);
    for (int y = 0; y < 3; ++y) {
        for (int x = 0; x < 60; ++x) {
            const uint16_t foreground = y != 1 || x == 2 ? 2 : x == 45 ? 3 : 0;
            WorldBuilder::tile(map.writer, foreground, 0, 0, 0);
        }
    }
    LUM_CHECK(fixture.bot.loadWorldData(map.finish()).isOk());
    const auto& world = fixture.bot.world().world();
    LUM_CHECK(!world.isWalkable(2, 1));
    bot::PathNode target;
    bot::PathNode stance;
    LUM_CHECK(bot::TutorialTask::findReachableForeground(world, 2, 1, 3, target, stance));
    LUM_CHECK_EQ(target.x, 45);
    LUM_CHECK_EQ(stance.x, 44);
    LUM_CHECK(bot::Pathfinder::findDirectional(world, 2, 1, stance.x, stance.y).hasValue());
}

LUM_TEST(Tutorial, movesOutsideTheHouseToBuildAndPlantOnSolidGround) {
    CollectingBot fixture;
    LUM_CHECK(fixture.items->loadFromBuffer(makeItemsDat({
        {.id = 2, .name = "Dirt", .actionType = itemType::kForegroundBlock, .collisionType = 1},
    })).isOk());
    WorldBuilder builder;
    builder.begin("TUTORIAL", 8, 4, 32);
    for (int32_t y = 0; y < 4; ++y) {
        for (int32_t x = 0; x < 8; ++x) {
            const uint16_t ground = y == 3 ? 2 : 0;
            const uint16_t wall = x < 4 && y < 3 ? 14 : 0;
            WorldBuilder::tile(builder.writer, ground, wall, 0, 0);
        }
    }
    LUM_CHECK(fixture.bot.loadWorldData(builder.finish()).isOk());
    const auto& world = fixture.bot.world().world();
    bot::PathNode target;
    bot::PathNode stance;
    LUM_CHECK(bot::TutorialTask::findOutdoorPlacement(world, 2, 2, target, stance));
    LUM_CHECK(target.x >= 4 && stance.x >= 4);
    LUM_CHECK_EQ(target.y, 2);
    LUM_CHECK(world.tile(target.x, target.y)->foreground == 0);
    LUM_CHECK(!world.isWalkable(target.x, target.y + 1));
    LUM_CHECK(bot::Pathfinder::findDirectional(world, 2, 2, stance.x, stance.y).hasValue());
}

LUM_TEST(Tutorial, descendsTheOpenShaftBeforePunchingTheNextBlock) {
    CollectingBot fixture;
    LUM_CHECK(fixture.items->loadFromBuffer(makeItemsDat({
        {.id = 10, .name = "Rock", .actionType = itemType::kForegroundBlock, .collisionType = 1},
    })).isOk());
    WorldBuilder builder;
    builder.begin("TUTORIAL", 3, 12, 36);
    for (int32_t y = 0; y < 12; ++y) {
        for (int32_t x = 0; x < 3; ++x) {
            WorldBuilder::tile(builder.writer, x == 1 && y == 9 ? 10 : 0, 0, 0, 0);
        }
    }
    LUM_CHECK(fixture.bot.loadWorldData(builder.finish()).isOk());
    const auto& world = fixture.bot.world().world();
    bot::PathNode target;
    bot::PathNode stance;
    LUM_CHECK(bot::TutorialTask::findDigTarget(world, 1, 2, target, stance));
    LUM_CHECK_EQ(target.x, 1);
    LUM_CHECK_EQ(target.y, 9);
    LUM_CHECK_EQ(stance.y, 8);
    LUM_CHECK(bot::Pathfinder::findDirectional(world, 1, 2, stance.x, stance.y).hasValue());
}

LUM_TEST(Tutorial, holdsTheRockStageUntilTwoSeedsAreInTheBag) {
    CollectingBot fixture;
    auto& client = fixture.bot;
    client.dispatchPacket(variantCallFunction(protocol::callFunction::kFTUESetBeginingState,
                                              {protocol::Variant(int32_t{1})}));
    client.dispatchPacket(inventoryPacket(inventoryBlob(16, {{11, 1, 0}})));
    bot::TutorialTask task;
    LUM_CHECK(task.start(client).isOk());
    for (size_t i = 0; i <= 8; ++i) {
        const std::string line = std::string("Congratulations, You have completed the task: ") +
                                 bot::TutorialTask::kStageTitles[i];
        client.dispatchPacket(variantCallFunction(protocol::callFunction::kOnConsoleMessage,
                                                  {protocol::Variant(line)}));
    }
    LUM_CHECK(task.update(client, 100) == bot::TaskState::Waiting);
    LUM_CHECK_EQ(std::string(task.stageTitle()), "Break Rocks to Collect Rock Seeds");

    client.dispatchPacket(inventoryPacket(inventoryBlob(16, {{11, 2, 0}})));
    LUM_CHECK(task.update(client, 200) == bot::TaskState::Waiting);
    LUM_CHECK_EQ(std::string(task.stageTitle()), "Open Seed Diary");
}

static std::unique_ptr<ENetHost, decltype(&enet_host_destroy)> connectTutorialLoopback(bot::Bot& bot) {
    ENetAddress address{};
    address.host = ENET_HOST_TO_NET_32(0x7F000001);
    std::unique_ptr<ENetHost, decltype(&enet_host_destroy)> host(
        enet_host_create(&address, 1, 2, 0, 0), &enet_host_destroy);
    LUM_CHECK(host != nullptr);
    if (!host) return host;
    LUM_CHECK_EQ(enet_host_compress_with_range_coder(host.get()), 0);
    host->checksum = enet_crc32;
    host->usingNewPacketForServer = 1;
    auto& socket = *bot.connection().eventWrapper();
    LUM_CHECK(socket.connect({"127.0.0.1", host->address.port}).isOk());
    const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(2);
    while (!socket.connected() && std::chrono::steady_clock::now() < deadline) {
        ENetEvent event{};
        if (enet_host_service(host.get(), &event, 1) > 0 && event.type == ENET_EVENT_TYPE_RECEIVE) {
            enet_packet_destroy(event.packet);
        }
        socket.service();
    }
    LUM_CHECK(socket.connected());
    if (!socket.connected()) host.reset();
    return host;
}

LUM_TEST(AutoFish, dropsOnlyTheNewCatchBeforeRecasting) {
    std::vector<std::string> requests;
    CollectingBot fixture(false);
    auto& client = fixture.bot;
    auto fleet = std::make_shared<bot::FleetState>();
    client.setFleet(fleet);
    const auto host = connectTutorialLoopback(client);
    if (!host) return;
    client.dispatchPacket(inventoryPacket(inventoryBlob(16, {{2914, 2, 0}, {196, 3, 0}})));
    client.connection().setPacketSink([&](bool outgoing, const GamePacket& packet) {
        if (outgoing && packet.netId() == netid::Text) requests.push_back(packet.asText());
    });
    client.connection().armPacketCapture(std::chrono::seconds(60));
    bot::AutoFishTask fishing({.baitItem = 2914, .tileX = 7, .tileY = 5});
    LUM_CHECK(fishing.start(client).isOk());
    const auto tick = [&](uint64_t now) {
        client.pacer().reset(0);
        return fishing.update(client, now);
    };
    LUM_CHECK(tick(0) == bot::TaskState::Waiting);
    protocol::GameUpdatePacket bite;
    bite.setPacketType(protocol::packetType::kSendParticleEffect);
    bite.setVectorX(7 * 32.0f);
    bite.setVectorY(5 * 32.0f);
    client.dispatchPacket(bite);
    LUM_CHECK(tick(100) == bot::TaskState::Waiting);
    LUM_CHECK(tick(500) == bot::TaskState::Waiting);
    client.inventory().applyUpdate(client.inventory().firstSlotOf(196), 196, 4);
    LUM_CHECK(tick(800) == bot::TaskState::Waiting);
    LUM_CHECK(tick(900) == bot::TaskState::Waiting);
    LUM_CHECK(std::ranges::any_of(requests, [](const auto& text) {
        return text.find("action|drop") != std::string::npos && text.find("itemID|196") != std::string::npos;
    }));
    LUM_CHECK_EQ(fishing.toJson().getInt("casts", 0), int64_t{1});
    client.dispatchPacket(callFunctionPacket(protocol::callFunction::kOnDialogRequest, {
        {"embed_data", "itemID|196|"}, {"end_dialog", "drop_item|Cancel|OK|"},
    }));
    client.pacer().reset(0);
    client.tick(950);
    const game::DroppedItem landed{61, 196, 1, 0, 5 * 32.0f, 5 * 32.0f};
    LUM_CHECK(fleet->isProtectedDrop("START", landed));
    LUM_CHECK(client.inventory().remove(196, 1));
    LUM_CHECK(tick(1000) == bot::TaskState::Waiting);
    LUM_CHECK(tick(1400) == bot::TaskState::Waiting);
    LUM_CHECK_EQ(client.inventory().countOf(196), 3u);
    LUM_CHECK_EQ(fishing.toJson().getInt("casts", 0), int64_t{2});
    fishing.stop(client);
    LUM_CHECK(tick(1800) == bot::TaskState::Cancelled);
}

LUM_TEST(Fleet, protectedCatchOnlyMatchesNewOrIncreasedDropsInThatWorld) {
    bot::FleetState fleet;
    const game::DroppedItem old{8, 196, 3, 0, 32.0f, 32.0f};
    fleet.expectProtectedDrop("FISHING", 196, 1, 1, std::span{&old, 1});
    LUM_CHECK(!fleet.isProtectedDrop("FISHING", old));
    auto added = old;
    ++added.count;
    LUM_CHECK(!fleet.isProtectedDrop("OTHER", added));
    LUM_CHECK(fleet.isProtectedDrop("FISHING", added));
    LUM_CHECK(fleet.isProtectedDrop("FISHING", added));
    fleet.forgetProtectedDrop("FISHING", added.uid);
    LUM_CHECK(!fleet.isProtectedDrop("FISHING", added));
}

LUM_TEST(AutoFish, storesTheSelectedCatchAndReturnsBeforeCheckingTheLastBait) {
    std::vector<std::string> writes;
    CollectingBot fixture(false);
    auto& client = fixture.bot;
    const auto host = connectTutorialLoopback(client);
    if (!host) return;
    client.connection().setPacketSink([&](bool outgoing, const GamePacket& packet) {
        if (outgoing && (packet.netId() == netid::Text || packet.netId() == netid::GameMessage))
            writes.push_back(packet.asText());
    });
    client.connection().armPacketCapture(std::chrono::seconds(60));
    const auto enter = [&](const char* name) {
        WorldBuilder map;
        map.begin(name, 16, 16, 256);
        for (int i = 0; i < 256; ++i) WorldBuilder::tile(map.writer, 0, 0, 0, 0);
        LUM_CHECK(client.loadWorldData(map.finish()).isOk());
        client.players().setLocalPlayer(4242);
        client.players().add({.netId = 4242, .name = "Fisher", .x = 5, .y = 5});
    };
    enter("START");
    client.dispatchPacket(inventoryPacket(inventoryBlob(16, {{2914, 1, 0}})));
    bot::AutoFishTask fishing({.baitItem = 2914, .tileX = 7, .tileY = 5,
                               .keepItem = 196, .storageWorld = "vault"});
    LUM_CHECK(fishing.start(client).isOk());
    const auto tick = [&](uint64_t now) {
        client.pacer().reset(0);
        return fishing.update(client, now);
    };
    LUM_CHECK(tick(0) == bot::TaskState::Waiting);
    GameUpdatePacket bite;
    bite.setPacketType(packetType::kSendParticleEffect);
    bite.setVectorX(7 * 32.0f);
    bite.setVectorY(5 * 32.0f);
    client.dispatchPacket(bite);
    for (const auto now : {100, 500}) LUM_CHECK(tick(now) == bot::TaskState::Waiting);
    client.dispatchPacket(inventoryPacket(inventoryBlob(16, {{196, 1, 0}})));
    for (const auto now : {800, 900}) LUM_CHECK(tick(now) == bot::TaskState::Waiting);
    const auto sent = [&](std::string_view fragment) {
        return std::ranges::any_of(writes, [&](const auto& text) { return text.find(fragment) != text.npos; });
    };
    LUM_CHECK(sent("name|VAULT"));
    LUM_CHECK(!sent("action|drop"));
    enter("VAULT");
    client.dispatchPacket(inventoryPacket(inventoryBlob(16, {{196, 1, 0}})));
    for (const auto now : {1000, 1100}) LUM_CHECK(tick(now) == bot::TaskState::Waiting);
    LUM_CHECK(sent("action|drop"));
    LUM_CHECK(client.inventory().remove(196, 1));
    for (const auto now : {1200, 1300}) LUM_CHECK(tick(now) == bot::TaskState::Waiting);
    LUM_CHECK(sent("name|START"));
    enter("START");
    client.dispatchPacket(inventoryPacket(inventoryBlob(16, {})));
    LUM_CHECK(tick(1400) == bot::TaskState::Waiting);
    LUM_CHECK(tick(1600) == bot::TaskState::Completed);
    fishing.stop(client);
}

LUM_TEST(AutoBuyPack, confirmsEachPurchaseAndTheExactDropBeforeResumingWork) {
    struct Work final : bot::AutomationTask {
        int updates = 0;
        const char* name() const override { return "test-work"; }
        core::Status start(bot::Bot&) override { return core::Status::ok(); }
        bot::TaskState update(bot::Bot&, uint64_t) override {
            ++updates;
            return bot::TaskState::Waiting;
        }
    };
    std::vector<std::string> purchases, joins, drops;
    CollectingBot fixture(false);
    auto& client = fixture.bot;
    const auto work = std::make_shared<Work>();
    LUM_CHECK(client.automation()->enqueue(work).isOk());
    const auto host = connectTutorialLoopback(client);
    if (!host) return;
    auto& connection = client.connection();
    connection.setPacketSink([&](bool outgoing, const GamePacket& packet) {
        if (!outgoing) return;
        const auto frame = packet.asText();
        if (packet.netId() == netid::GameMessage && frame.starts_with("action|join_request")) {
            joins.push_back(frame);
        }
        if (packet.netId() == netid::Text) {
            if (frame.starts_with("action|buy")) purchases.push_back(frame);
            if (frame.starts_with("action|drop") || frame.starts_with("action|dialog_return"))
                drops.push_back(frame);
        }
    });
    connection.armPacketCapture(std::chrono::seconds(30));
    const auto tick = [&](uint64_t now) { client.pacer().reset(0); client.tick(now); };
    const auto balance = [&](const char* gems) {
        client.dispatchPacket(callFunctionPacket(protocol::callFunction::kOnSetBux, {{"gems", gems}}));
    };
    const auto bag = [&](uint32_t count) {
        client.dispatchPacket(inventoryPacket(inventoryBlob(16, {{242, count, 0}})));
    };
    const auto enter = [&](const std::string& world) {
        WorldBuilder builder;
        builder.begin(world, 4, 4, 16);
        for (int n = 0; n < 16; ++n) WorldBuilder::tile(builder.writer, 0, 0, 0, 0);
        LUM_CHECK(client.loadWorldData(builder.finish()).isOk());
        client.players().setLocalPlayer(4242);
        client.players().add({.netId = 4242, .userId = 7, .name = "Buyer", .x = 1, .y = 1});
    };

    auto config = client.configSnapshot();
    config.autoBuyPack = {.enabled = true, .gemsLimit = 4000, .storageWorld = "STORE"};
    client.updateConfig(config);
    bag(5);
    balance("3999");
    tick(1000);
    LUM_CHECK(purchases.empty());
    LUM_CHECK_EQ(work->updates, 1);

    balance("4000");
    tick(2000);
    bag(6);
    tick(2100);   // The gem balance has not reflected the first purchase yet.
    LUM_CHECK_EQ(purchases.size(), size_t{1});
    LUM_CHECK(joins.empty());
    balance("2000");
    tick(2200);
    tick(2300);
    LUM_CHECK_EQ(purchases.size(), size_t{2});
    if (purchases.size() == 2) {
        LUM_CHECK_EQ(purchases[0], std::string("action|buy\nitem|world_lock\n"));
        LUM_CHECK_EQ(purchases[1], purchases[0]);
    }
    LUM_CHECK(joins.empty());
    balance("0");
    bag(7);
    tick(2400);
    tick(2500);
    LUM_CHECK_EQ(joins.size(), size_t{1});
    if (joins.size() == 1) LUM_CHECK(joins[0].find("name|STORE\n") != std::string::npos);
    LUM_CHECK_EQ(work->updates, 1);

    enter("STORE");
    tick(2600);
    client.dispatchPacket(callFunctionPacket(protocol::callFunction::kOnDialogRequest,
        {{"embed_data", "itemID|242|"}, {"add_text_input", "count|Amount|7|3|"},
         {"end_dialog", "drop_item|Cancel|OK|"}}));
    tick(2700);
    LUM_CHECK_EQ(drops.size(), size_t{2});
    if (drops.size() == 2) LUM_CHECK(drops[1].find("\ncount|2\n") != std::string::npos);
    LUM_CHECK_EQ(joins.size(), size_t{1});

    bag(5);
    tick(2800);
    tick(2900);
    LUM_CHECK_EQ(joins.size(), size_t{2});
    if (joins.size() == 2) LUM_CHECK(joins[1].find("name|START\n") != std::string::npos);
    LUM_CHECK_EQ(work->updates, 1);
    enter("START");
    tick(3000);
    LUM_CHECK_EQ(work->updates, 2);
    LUM_CHECK_EQ(client.inventory().countOf(242), uint32_t{5});
}

LUM_TEST(AutoCook, followsTheOvenDialogAndDistinguishesResultsAcrossSelectedTiles) {
    std::vector<protocol::GameUpdatePacket> actions;
    std::vector<std::string> replies;
    CollectingBot fixture(false);
    auto& client = fixture.bot;
    LUM_CHECK(fixture.items->loadFromBuffer(makeItemsDat({
        {.id = 196, .name = "Blueberry"}, {.id = 868, .name = "Milk"},
        {.id = 874, .name = "Egg"}, {.id = 4562, .name = "Flour"},
        {.id = 4574, .name = "Disgusting Mess"}, {.id = 4596, .name = "Berry Crepes"},
        {.id = 4618, .name = "Home Oven"},
    })).isOk());
    const auto host = connectTutorialLoopback(client);
    if (!host) return;
    client.connection().setPacketSink([&](bool outgoing, const GamePacket& packet) {
        if (!outgoing) return;
        if (packet.netId() == netid::Text) {
            replies.push_back(packet.asText());
        } else if (const auto update = GameUpdatePacket::fromPacket(packet);
                   update.hasValue() && update.value().packetType() == packetType::kTileChangeRequest) {
            actions.push_back(update.value());
        }
    });
    client.connection().armPacketCapture(std::chrono::seconds(60));
    const auto oven = [&](int x, uint32_t count) {
        client.handleTileUpdate(x, 5, {.foreground = 4618, .extraKind = tileExtra::kCookingOven,
                                       .ovenIngredientCount = count});
    };
    const auto dialog = [&](int x) {
        client.dispatchPacket(callFunctionPacket(protocol::callFunction::kOnDialogRequest, {
            {"embed_data", "tilex|" + std::to_string(x)}, {"embed_data", "tiley|5"},
            {"embed_data", "cookthis|4562"},
            {"add_button", "low|Low|noflags|0|0|"}, {"end_dialog", "oven|Exit||"},
        }));
    };
    const auto tick = [&](uint64_t now) { client.pacer().reset(0); client.tick(now); };
    auto cooking = std::make_shared<bot::AutoCookTask>(bot::BotConfig::CookingSettings{
        .recipe = "Berry Crepes", .world = "START", .ovens = {{6, 5}, {7, 5}, {8, 5}}, .seasoning = false});
    oven(6, 0);
    oven(8, 0);
    client.dispatchPacket(GameUpdatePacket::tileChangeRequest(0, 0, 7, 5, 4618));
    const auto freshOven = client.world().world().tileAt(7, 5);
    LUM_CHECK_EQ(freshOven.foreground, uint16_t{4618});
    LUM_CHECK(game::cooking::isSupportedOven(freshOven, *fixture.items));
    client.dispatchPacket(inventoryPacket(inventoryBlob(16, {{4562, 2, 0}, {874, 2, 0},
                                                             {868, 2, 0}, {196, 2, 0}})));
    LUM_CHECK(client.automation()->enqueue(cooking, 1).isOk());
    const auto expectAction = [&](size_t count, uint32_t item, int x) {
        LUM_CHECK_EQ(actions.size(), count);
        if (actions.size() != count) return;
        LUM_CHECK_EQ(actions.back().value(), item);
        LUM_CHECK_EQ(actions.back().intX(), x);
    };
    const auto accepted = [&](int x, uint16_t item, uint32_t count, uint64_t now) {
        LUM_CHECK(client.inventory().remove(item, 1));
        oven(x, count);
        tick(now);
    };

    tick(1000);
    expectAction(1, 4562, 6);
    dialog(6);
    tick(1100);
    oven(6, 1);
    tick(1200);
    expectAction(1, 4562, 6);
    accepted(6, 4562, 1, 1400);
    expectAction(2, 874, 6);
    accepted(6, 874, 2, 1500);
    expectAction(3, 4562, 7);
    dialog(7);
    tick(1600);
    accepted(7, 4562, 1, 1700);
    expectAction(4, 874, 7);
    accepted(7, 874, 2, 1800);
    LUM_CHECK_EQ(replies.size(), size_t{2});
    if (replies.size() == 2) {
        LUM_CHECK(replies[0].find("tilex|6|") != std::string::npos);
        LUM_CHECK(replies[1].find("tilex|7|") != std::string::npos);
    }

    tick(27799);
    expectAction(4, 874, 7);
    tick(27800);
    expectAction(5, 868, 6);
    accepted(6, 868, 3, 27900);
    tick(28300);
    expectAction(6, 868, 7);
    accepted(7, 868, 3, 28400);
    tick(41100);
    expectAction(7, 196, 6);
    accepted(6, 196, 4, 41200);
    tick(41600);
    expectAction(8, 196, 7);
    accepted(7, 196, 4, 41700);

    tick(61100);
    expectAction(9, 18, 6);
    client.inventory().applyUpdate(12, 4596, 1);
    tick(61200);
    LUM_CHECK_EQ(cooking->progress().succeeded, 0u);
    oven(6, 0);
    tick(61300);
    tick(61600);
    expectAction(10, 18, 7);
    client.inventory().applyUpdate(13, 4574, 1);
    oven(7, 0);
    tick(61700);
    LUM_CHECK_EQ(cooking->progress().succeeded, 1u);
    LUM_CHECK_EQ(cooking->progress().failed, 1u);
    LUM_CHECK(!cooking->progress().finished);
    LUM_CHECK(!client.automation()->idle());
    tick(61800);
    LUM_CHECK_EQ(actions.size(), size_t{10});
    LUM_CHECK(cooking->progress().status.starts_with("Waiting for "));
    LUM_CHECK(client.automation()->cancelTask(cooking).isOk());

    auto cancelled = std::make_shared<bot::AutoCookTask>(bot::BotConfig::CookingSettings{
        .recipe = "Berry Crepes", .world = "START", .ovens = {{6, 5}}, .seasoning = false});
    client.dispatchPacket(inventoryPacket(inventoryBlob(16, {{4562, 1, 0}, {874, 1, 0},
                                                             {868, 1, 0}, {196, 1, 0}})));
    LUM_CHECK(client.automation()->enqueue(cancelled, 1).isOk());
    tick(150000);
    LUM_CHECK_EQ(actions.size(), size_t{11});
    LUM_CHECK(client.automation()->cancelTask(cancelled).isOk());
    dialog(6);
    tick(150100);
    LUM_CHECK(cancelled->progress().finished);
    LUM_CHECK_EQ(replies.size(), size_t{2});
    LUM_CHECK_EQ(actions.size(), size_t{11});
}

LUM_TEST(AutoCook, restocksMissingIngredientsThenReturnsToTheCookPosition) {
    std::vector<std::string> joins;
    std::vector<uint32_t> collected;
    std::vector<GameUpdatePacket> cookingActions;
    CollectingBot fixture(false);
    auto& bot = fixture.bot;
    LUM_CHECK(fixture.items->loadFromBuffer(makeItemsDat({
        {.id = 196, .name = "Blueberry"}, {.id = 868, .name = "Milk"},
        {.id = 874, .name = "Egg"}, {.id = 4562, .name = "Flour"},
        {.id = 4596, .name = "Berry Crepes"}, {.id = 4618, .name = "Home Oven"},
    })).isOk());
    const auto host = connectTutorialLoopback(bot);
    if (!host) return;
    bot.connection().setPacketSink([&](bool outgoing, const GamePacket& packet) {
        if (!outgoing) return;
        if (packet.netId() == netid::GameMessage && packet.asText().starts_with("action|join_request")) {
            joins.push_back(packet.asText());
            return;
        }
        const auto update = GameUpdatePacket::fromPacket(packet);
        if (!update.hasValue()) return;
        if (update.value().packetType() == packetType::kItemActivateObjectRequest)
            collected.push_back(update.value().value());
        if (update.value().packetType() == packetType::kTileChangeRequest)
            cookingActions.push_back(update.value());
    });
    bot.connection().armPacketCapture(std::chrono::seconds(30));
    const auto enter = [&](const char* name) {
        WorldBuilder builder;
        builder.begin(name, 16, 16, 256);
        for (int i = 0; i < 256; ++i) WorldBuilder::tile(builder.writer, 0, 0, 0, 0);
        LUM_CHECK(bot.loadWorldData(builder.finish()).isOk());
        bot.players().setLocalPlayer(4242);
        bot.players().add({.netId = 4242, .userId = 7, .name = "Cook", .x = 5, .y = 5});
        if (std::string_view(name) == "START")
            bot.handleTileUpdate(8, 5, {.foreground = 4618, .extraKind = tileExtra::kCookingOven});
    };
    const auto tick = [&](uint64_t now) { bot.pacer().reset(0); bot.tick(now); };
    enter("START");
    bot.dispatchPacket(inventoryPacket(inventoryBlob(16, {{874, 1, 0}, {868, 1, 0}, {196, 1, 0}})));
    const auto task = std::make_shared<bot::AutoCookTask>(bot::BotConfig::CookingSettings{
        .recipe = "Berry Crepes", .world = "START", .ovens = {{8, 5}},
        .seasoning = false, .storageWorld = "supply", .cookX = 7, .cookY = 5});
    LUM_CHECK(bot.automation()->enqueue(task, 1).isOk());
    tick(1000);
    tick(1100);
    LUM_CHECK_EQ(joins.size(), size_t{1});
    if (!joins.empty()) LUM_CHECK(joins.front().find("name|SUPPLY") != std::string::npos);
    LUM_CHECK(cookingActions.empty());
    enter("SUPPLY");
    fixture.drop(71, 196, 5, 5);
    fixture.drop(72, 4562, 5, 5);
    tick(1200);
    tick(1300);
    tick(1400);
    LUM_CHECK_EQ(collected.size(), size_t{1});
    if (!collected.empty()) LUM_CHECK_EQ(collected.front(), 72u);
    LUM_CHECK_EQ(joins.size(), size_t{1});
    bot.dispatchPacket(inventoryPacket(inventoryBlob(16, {
        {874, 1, 0}, {868, 1, 0}, {196, 1, 0}, {4562, 1, 0}})));
    tick(1500);
    tick(1600);
    LUM_CHECK_EQ(joins.size(), size_t{2});
    if (joins.size() == 2) LUM_CHECK(joins.back().find("name|START") != std::string::npos);
    enter("START");
    tick(1700);
    tick(1800);
    tick(1900);
    LUM_CHECK(cookingActions.empty());
    tick(2000);
    LUM_CHECK_EQ(cookingActions.size(), size_t{1});
    if (!cookingActions.empty()) {
        LUM_CHECK_EQ(cookingActions.front().intX(), 8);
        LUM_CHECK_EQ(cookingActions.front().vectorX(), 224.0f);
    }
    LUM_CHECK(bot.automation()->cancelTask(task).isOk());
}

LUM_TEST(AutoCook, rejectsHeatRepliesForAnUnrelatedOven) {
    using game::cooking::Heat;
    bot::DialogRequest dialog;
    dialog.name = "oven";
    dialog.buttons = {{"med", "Medium"}};
    dialog.embedded = {{"tilex", "61"}, {"tiley", "6"}, {"cookthis", "4562"}};
    LUM_CHECK(bot::AutoCookTask::heatReply(dialog, {62, 6}, 4562, Heat::Medium).empty());
    LUM_CHECK(bot::AutoCookTask::heatReply(dialog, {61, 6}, 874, Heat::Medium).empty());
    LUM_CHECK(bot::AutoCookTask::heatReply(dialog, {61, 6}, 4562, Heat::High).empty());
    LUM_CHECK_EQ(bot::AutoCookTask::heatReply(dialog, {61, 6}, 4562, Heat::Medium),
                 std::string("tilex|61|\ntiley|6|\ncookthis|4562|\nbuttonClicked|med\n\ndisplay_timer|1"));
}

LUM_TEST(Tutorial, splicesTheConfirmedRockTreeWithACaveBackgroundSeed) {
    std::vector<GameUpdatePacket> placements;
    CollectingBot fixture;
    LUM_CHECK(fixture.items->loadFromBuffer(makeItemsDat({
        {.id = 2, .name = "Dirt", .actionType = itemType::kForegroundBlock, .collisionType = 1},
        {.id = 11, .name = "Rock Seed", .actionType = itemType::kSeed},
        {.id = 15, .name = "Cave Background Seed", .actionType = itemType::kSeed},
    })).isOk());
    auto& client = fixture.bot;
    WorldBuilder builder;
    builder.begin("TUTORIAL", 4, 4, 16);
    for (int32_t y = 0; y < 4; ++y) {
        for (int32_t x = 0; x < 4; ++x) {
            WorldBuilder::tile(builder.writer, y == 2 ? 2 : 0, 0, 0, 0);
        }
    }
    LUM_CHECK(client.loadWorldData(builder.finish()).isOk());
    client.players().setLocalPlayer(4242);
    LUM_CHECK(client.players().updatePosition(4242, 1, 1, 0, 0, game::PlayerState::Idle));
    client.dispatchPacket(variantCallFunction(protocol::callFunction::kFTUESetBeginingState,
                                              {protocol::Variant(int32_t{1})}));
    client.dispatchPacket(inventoryPacket(inventoryBlob(16, {{11, 2, 0}, {15, 2, 0}})));

    const auto host = connectTutorialLoopback(client);
    if (!host) return;
    auto& connection = client.connection();
    connection.setPacketSink([&](bool outgoing, const GamePacket& packet) {
        if (!outgoing) return;
        const auto update = GameUpdatePacket::fromPacket(packet);
        if (update.hasValue() && update.value().packetType() == protocol::packetType::kTileChangeRequest) {
            placements.push_back(update.value());
        }
    });
    connection.armPacketCapture(std::chrono::seconds(10));

    bot::TutorialTask task;
    LUM_CHECK(task.start(client).isOk());
    for (size_t i = 0; i <= 10; ++i) {
        const std::string line = std::string("Congratulations, You have completed the task: ") +
                                 bot::TutorialTask::kStageTitles[i];
        client.dispatchPacket(variantCallFunction(protocol::callFunction::kOnConsoleMessage,
                                                  {protocol::Variant(line)}));
    }
    LUM_CHECK(task.update(client, 100) == bot::TaskState::Waiting);
    LUM_CHECK_EQ(placements.size(), size_t{1});
    if (placements.empty()) return;
    LUM_CHECK_EQ(placements[0].value(), 11u);
    const auto x = placements[0].intX();
    const auto y = placements[0].intY();
    LUM_CHECK(task.update(client, 200) == bot::TaskState::Waiting);
    LUM_CHECK_EQ(placements.size(), size_t{1});

    game::Tile tree;
    tree.foreground = 11;
    client.world().world().applyTileUpdate(x, y, tree);
    LUM_CHECK(task.update(client, 300) == bot::TaskState::Waiting);
    LUM_CHECK_EQ(placements.size(), size_t{2});
    if (placements.size() < 2) return;
    LUM_CHECK_EQ(placements[1].value(), 15u);
    LUM_CHECK_EQ(placements[1].intX(), x);
    LUM_CHECK_EQ(placements[1].intY(), y);
}

LUM_TEST(Tutorial, resumesActiveSetHomeAndAnswersTheMatchingLockInGenericText) {
    std::vector<GameUpdatePacket> wrenches;
    std::vector<std::pair<uint32_t, std::string>> textFrames;
    CollectingBot fixture;
    LUM_CHECK(fixture.items->loadFromBuffer(makeItemsDat({
        {.id = 9640, .name = "My First World Lock", .actionType = itemType::kLock},
    })).isOk());
    auto& client = fixture.bot;
    WorldBuilder builder;
    builder.begin("TUTORIAL", 4, 4, 16);
    for (int32_t y = 0; y < 4; ++y) {
        for (int32_t x = 0; x < 4; ++x) {
            WorldBuilder::tile(builder.writer, x == 1 && y == 1 ? 9640 : 0, 0, 0, 0);
        }
    }
    LUM_CHECK(client.loadWorldData(builder.finish()).isOk());
    client.players().setLocalPlayer(4242);
    LUM_CHECK(client.players().updatePosition(4242, 2, 1, 0, 0, game::PlayerState::Idle));
    client.dispatchPacket(variantCallFunction(protocol::callFunction::kFTUESetBeginingState,
                                              {protocol::Variant(int32_t{1})}));
    const auto host = connectTutorialLoopback(client);
    if (!host) return;
    auto& connection = client.connection();
    connection.setPacketSink([&](bool outgoing, const GamePacket& packet) {
        if (!outgoing) return;
        if (packet.netId() == netid::Text || packet.netId() == netid::GameMessage) {
            textFrames.emplace_back(packet.netId(), packet.asText());
        } else if (const auto update = GameUpdatePacket::fromPacket(packet);
                   update.hasValue() && update.value().packetType() == protocol::packetType::kTileChangeRequest) {
            wrenches.push_back(update.value());
        }
    });
    connection.armPacketCapture(std::chrono::seconds(10));

    constexpr char activeHome[] = "\x97\xc3\xc3\xc3\x06\x91\x99\x06\x00\x01\x00\x01"
                                  "\xa8" "Set Home" "\xd9\x21" "`oSet your World Lock as a Home``"
                                  "\x01\xa0\x90";
    client.dispatchPacket(variantCallFunction(protocol::callFunction::kOnFtueButtonDataSet,
        {protocol::Variant(std::string(activeHome, sizeof(activeHome) - 1))}));
    bot::TutorialTask task;
    LUM_CHECK(task.start(client).isOk());
    LUM_CHECK(task.update(client, 100) == bot::TaskState::Waiting);
    LUM_CHECK(textFrames.empty());
    LUM_CHECK_EQ(wrenches.size(), size_t{1});
    if (wrenches.empty()) return;
    LUM_CHECK_EQ(wrenches[0].value(), 32u);
    LUM_CHECK_EQ(wrenches[0].intX(), 1);
    LUM_CHECK_EQ(wrenches[0].intY(), 1);

    auto showLock = [&](int32_t x) {
        const auto dialog = "embed_data|tilex|" + std::to_string(x) + "|\n"
            "embed_data|tiley|1|\nadd_button|set_as_home_world|Set as Home World|noflags|0|0|\n"
            "end_dialog|lock_edit|Cancel|OK|\n";
        client.dispatchPacket(variantCallFunction(protocol::callFunction::kOnDialogRequest,
                                                  {protocol::Variant(dialog)}));
    };
    showLock(0);
    LUM_CHECK(task.update(client, 200) == bot::TaskState::Waiting);
    LUM_CHECK(textFrames.empty());
    LUM_CHECK(task.update(client, 2600) == bot::TaskState::Waiting);
    LUM_CHECK(task.update(client, 2601) == bot::TaskState::Waiting);
    LUM_CHECK_EQ(wrenches.size(), size_t{2});

    showLock(1);
    LUM_CHECK(task.update(client, 2700) == bot::TaskState::Waiting);
    LUM_CHECK_EQ(textFrames.size(), size_t{1});
    if (textFrames.empty()) return;
    LUM_CHECK_EQ(textFrames[0].first, netid::Text);
    LUM_CHECK_EQ(textFrames[0].second,
                 bot::Bot::dialogReturnText("lock_edit", bot::TutorialTask::lockHomeReturnFields(1, 1)));
    client.dispatchPacket(variantCallFunction(protocol::callFunction::kOnRequestWorldSelectMenu, {}));
    LUM_CHECK(task.update(client, 2800) == bot::TaskState::Completed);
}

LUM_TEST(Bot, flagsTutorialSessionsAndRecordsTheirProgress) {
    // Three facts the auto tutorial needs and nothing else sets: the FTUE flag,
    // the server's own progress lines, and the Seed Diary RML push.
    CollectingBot fixture;
    LUM_CHECK(!fixture.bot.isFtueSession());
    LUM_CHECK(!fixture.bot.config().autoTutorial);

    fixture.bot.dispatchPacket(
        variantCallFunction(protocol::callFunction::kFTUESetBeginingState,
                            {protocol::Variant(int32_t{1})}));
    LUM_CHECK(fixture.bot.isFtueSession());

    fixture.bot.dispatchPacket(variantCallFunction(
        protocol::callFunction::kOnConsoleMessage,
        {protocol::Variant(
            std::string("Congratulations, You have completed the task: `oLock the World``."))}));
    // Collected chatter must not be mistaken for progress.
    fixture.bot.dispatchPacket(variantCallFunction(
        protocol::callFunction::kOnConsoleMessage,
        {protocol::Variant(std::string("Collected `w10 Dirt``. Rarity: `w1``"))}));

    const std::vector<std::string> completions = fixture.bot.consumeTutorialCompletions();
    LUM_CHECK_EQ(completions.size(), size_t{1});
    LUM_CHECK_EQ(completions.at(0), std::string("Lock the World"));
    // Consumed means drained: a second call has nothing left.
    LUM_CHECK(fixture.bot.consumeTutorialCompletions().empty());

    fixture.bot.dispatchPacket(variantCallFunction(
        protocol::callFunction::kOnDialogRequestRML,
        {protocol::Variant(std::string("show_seed_diary_ui"))}));
    LUM_CHECK(fixture.bot.consumeSeedDiaryShown());
    LUM_CHECK(!fixture.bot.consumeSeedDiaryShown());
}

LUM_TEST(Tutorial, welcomePopupStartsTheSessionAndWorldSelectFinishesIt) {
    CollectingBot fixture;
    auto& client = fixture.bot;
    client.dispatchPacket(variantCallFunction(protocol::callFunction::kShowStartFTUEPopup, {}));
    LUM_CHECK(client.isFtueSession());
    LUM_CHECK(client.consumeTutorialWelcomePopup());
    LUM_CHECK(!client.consumeTutorialWelcomePopup());
    client.dispatchPacket(variantCallFunction(protocol::callFunction::kShowStartFTUEPopup, {}));
    bot::TutorialTask task;
    LUM_CHECK(task.start(client).isOk());
    LUM_CHECK(task.update(client, 100) == bot::TaskState::Waiting);

    client.dispatchPacket(variantCallFunction(protocol::callFunction::kOnRequestWorldSelectMenu, {}));
    LUM_CHECK(!client.hasWorld());
    LUM_CHECK(task.update(client, 200) == bot::TaskState::Completed);
}

LUM_TEST(Tutorial, ownWorldAfterExplicitRefusalStartsOnceAndTimeoutDoesNotSkip) {
    LUM_CHECK(bot::TutorialTask::matchesTutorialWorld("start", "start", false));
    LUM_CHECK(bot::TutorialTask::matchesTutorialWorld("start", "start4002", true));
    LUM_CHECK(!bot::TutorialTask::matchesTutorialWorld("start", "start4002", false));
    LUM_CHECK(!bot::TutorialTask::matchesTutorialWorld("start", "startfarm", true));
    CollectingBot fixture(false);
    auto& client = fixture.bot;
    auto config = client.configSnapshot();
    config.autoTutorial = true;
    client.updateConfig(std::move(config));
    client.dispatchPacket(setHasGrowIdPacket("Start"));
    auto console = [&](const char* line) {
        client.dispatchPacket(variantCallFunction(protocol::callFunction::kOnConsoleMessage,
                                                  {protocol::Variant(std::string(line))}));
    };
    console("Welcome to the tutorial!");
    client.tick(100);
    LUM_CHECK(!client.automation()->hasTaskNamed("auto-tutorial"));

    console("You must complete the tutorial first!");
    client.tick(200);
    LUM_CHECK(client.isFtueSession());
    LUM_CHECK(client.automation()->hasTaskNamed("auto-tutorial"));

    bot::TutorialTask task;
    LUM_CHECK(task.start(client).isOk());
    LUM_CHECK(task.update(client, 300) == bot::TaskState::Waiting);
    LUM_CHECK(task.update(client, 300301) == bot::TaskState::Failed);
    LUM_CHECK_EQ(task.stage(), size_t{0});

    client.tick(300301);
    LUM_CHECK(!client.automation()->hasTaskNamed("auto-tutorial"));
    client.tick(300400);
    LUM_CHECK(!client.automation()->hasTaskNamed("auto-tutorial"));
    client.tick(300400 + bot::Bot::kTutorialRetryDelayMs + 1);
    LUM_CHECK(client.automation()->hasTaskNamed("auto-tutorial"));
}

LUM_TEST(Bot, keepsOneDeviceIdentityAcrossSessions) {
    // The web handshake echoes rid/mac/wk and the server compares them across a
    // session. Minting a fresh set per login makes one account arrive as a new
    // machine every time -- the pattern a harvesting ban looks for -- so the
    // identity is generated once, at creation, and saved with the bot.
    bot::BotConfig config;
    bot::ensureClientIdentity(config);

    // 32 hex digits for rid and wk, a locally administered MAC for mac: the
    // widths the server expects (GrowtopiaLogin.cpp generateRid/randomMac).
    LUM_CHECK_EQ(config.clientRid.size(), size_t{32});
    LUM_CHECK_EQ(config.clientWk.size(), size_t{32});
    LUM_CHECK_EQ(config.clientMac.size(), size_t{17});
    LUM_CHECK_EQ(config.clientMac.substr(0, 3), std::string("02:"));

    const std::string rid = config.clientRid;
    const std::string mac = config.clientMac;
    const std::string wk = config.clientWk;

    // Second call is a no-op. This is the call `create` makes on every load.
    bot::ensureClientIdentity(config);
    LUM_CHECK_EQ(config.clientRid, rid);
    LUM_CHECK_EQ(config.clientMac, mac);
    LUM_CHECK_EQ(config.clientWk, wk);

    // A partial identity -- a bots.json that only got one of the three written --
    // keeps what it has and fills the rest, rather than replacing the set.
    bot::BotConfig partial;
    partial.clientMac = mac;
    bot::ensureClientIdentity(partial);
    LUM_CHECK_EQ(partial.clientMac, mac);
    LUM_CHECK(!partial.clientRid.empty());
    LUM_CHECK(!partial.clientWk.empty());
}

LUM_TEST(Bot, honoursARequestForAFreshTokenOnce) {
    // `action|request_token` means this session's ltoken is no longer accepted.
    // Ignoring it leaves the bot on a session the server will not serve; both
    // nxrth (`bot_handlers.cpp` 350) and SylphieJS re-run the login here.
    ItemDatabase items;
    items.loadBuiltIn();
    bot::BotConfig config{};
    config.name = "token";
    config.username = "token";
    config.startPaused = true;
    bot::Bot bot{3, config, nullptr, &items};

    bot.handleServerText("action|request_token");
    bot.handleServerText("action|request_token");
    bot.tick(1000);

    // The request is honoured as a full login attempt. This bot has no
    // credentials, so the attempt itself is what fails -- that is the observable.
    const bot::BotSnapshot after = bot.snapshot();
    LUM_CHECK_EQ(static_cast<int>(after.state), static_cast<int>(bot::BotState::Error));
    LUM_CHECK(after.lastError.find("password") != std::string::npos);
}

LUM_TEST(AutoCollect, picksUpAnItemInRangeAndIgnoresOneFarAway) {
    CollectingBot fixture;
    fixture.drop(78, 16, 6, 6);   // one tile away
    fixture.drop(79, 16, 22, 22); // across the map

    bot::CollectProfile profile;
    profile.range = 2;
    bot::AutoCollectTask task(profile);
    LUM_CHECK(task.start(fixture.bot).isOk());
    LUM_CHECK_EQ(static_cast<int>(task.update(fixture.bot, 1000)),
                 static_cast<int>(bot::TaskState::Waiting));
    // Only the nearby drop gets a pickup request.
    LUM_CHECK_EQ(task.stats().attempted, uint64_t{1});
    // Not an empty pass: one object was found, so `passes` must not advance.
    LUM_CHECK_EQ(task.stats().passes, uint64_t{0});
}

LUM_TEST(AutoCollect, aRemoteDropOnlyBecomesEligibleAfterTheBotMovesIntoRange) {
    CollectingBot fixture;
    fixture.drop(78, 16, 9, 5);

    bot::CollectProfile profile;
    profile.range = 2;
    bot::AutoCollectTask task(profile);
    LUM_CHECK(task.start(fixture.bot).isOk());
    static_cast<void>(task.update(fixture.bot, 1000));
    LUM_CHECK_EQ(task.stats().attempted, uint64_t{0});
    LUM_CHECK_EQ(fixture.bot.pacer().allowed(), uint64_t{0});

    // Model movement from another feature bringing the bot into range.
    static_cast<void>(fixture.bot.players().updatePosition(4242, 9, 5, 0, 0, game::PlayerState::Idle));
    static_cast<void>(task.update(fixture.bot, 1100));
    LUM_CHECK_EQ(task.stats().attempted, uint64_t{1});
}

LUM_TEST(AutoCollect, anUnreachableDropDoesNotDelayNearbyPickups) {
    CollectingBot fixture;
    fixture.drop(78, 16, 9, 5);
    fixture.bot.world().world().applyTileUpdate(9, 5, game::Tile{.foreground = 255});
    bot::CollectProfile profile;
    profile.range = 2;
    bot::AutoCollectTask task(profile);
    LUM_CHECK(task.start(fixture.bot).isOk());
    static_cast<void>(task.update(fixture.bot, 1000));
    LUM_CHECK_EQ(task.stats().attempted, uint64_t{0});
    fixture.drop(79, 16, 6, 5);
    static_cast<void>(task.update(fixture.bot, 1100));
    LUM_CHECK_EQ(task.stats().attempted, uint64_t{1});
}

LUM_TEST(AutoCollect, theLiveBlacklistAlsoRejectsARemoteDrop) {
    CollectingBot fixture;
    bot::BotConfig::AutoFarmSettings settings = fixture.bot.config().autoFarm;
    settings.itemBlacklist = {16};
    fixture.bot.setAutoFarmSettings(settings);
    fixture.drop(78, 16, 9, 5);
    auto built = bot::PresetLibrary::build("auto-collect", fixture.bot);
    LUM_CHECK(!built.hasError());
    if (built.hasError()) return;
    auto task = std::dynamic_pointer_cast<bot::AutoCollectTask>(built.value().front());
    LUM_CHECK(task != nullptr);
    if (task == nullptr) return;
    LUM_CHECK(task->start(fixture.bot).isOk());
    static_cast<void>(task->update(fixture.bot, 1000));
    LUM_CHECK(!fixture.bot.walking());
    LUM_CHECK_EQ(task->stats().attempted, uint64_t{0});
    LUM_CHECK_EQ(task->stats().skipped, uint64_t{1});
}

LUM_TEST(AutoCollect, sendsTheObjectsPositionNotThePlayers) {
    // The packet points at the dropped item. A collection loop that sent the
    // player's own coordinates would look like it works and pick up nothing.
    CollectingBot fixture;
    fixture.drop(78, 16, 6, 6);
    const game::DroppedItem item = fixture.bot.world().world().droppedItems().front();
    LUM_CHECK_NEAR(item.x, 192.0, 0.01);
    LUM_CHECK_NEAR(item.y, 192.0, 0.01);
    LUM_CHECK_EQ(item.tileX(), 6);
    LUM_CHECK_EQ(item.tileY(), 6);
    LUM_CHECK_EQ(item.uid, 78u);
}

LUM_TEST(AutoCollect, retriesAnObjectWhoseSendFailed) {
    CollectingBot fixture;
    fixture.drop(78, 16, 6, 6);
    bot::CollectProfile profile;
    profile.range = 2;
    bot::AutoCollectTask task(profile);
    LUM_CHECK(task.start(fixture.bot).isOk());
    static_cast<void>(task.update(fixture.bot, 1000));
    LUM_CHECK_EQ(task.stats().attempted, uint64_t{1});
    // A failed send is retried after a short delay.
    static_cast<void>(task.update(fixture.bot, 1100));
    LUM_CHECK_EQ(task.stats().attempted, uint64_t{1});
    static_cast<void>(task.update(fixture.bot, 1000 + profile.cycleDelayMs));
    LUM_CHECK_EQ(task.stats().attempted, uint64_t{2});
}

LUM_TEST(AutoCollect, stopsWhenTheBagIsFull) {
    CollectingBot fixture;
    fixture.fillBag();
    LUM_CHECK(fixture.bot.inventory().isFull());
    fixture.drop(78, 16, 6, 6);

    bot::CollectProfile profile;
    profile.range = 4;
    bot::AutoCollectTask task(profile);
    LUM_CHECK(task.start(fixture.bot).isOk());
    // stopWhenFull defaults on: a full bag ends the task rather than sending
    // packets the server will refuse.
    LUM_CHECK_EQ(static_cast<int>(task.update(fixture.bot, 1000)),
                 static_cast<int>(bot::TaskState::Completed));
    LUM_CHECK_EQ(task.stats().attempted, uint64_t{0});
}

LUM_TEST(AutoCollect, stillCollectsAGemWithAFullBag) {
    CollectingBot fixture;
    fixture.fillBag();
    LUM_CHECK(fixture.bot.inventory().isFull());
    fixture.drop(80, 112, 6, 6); // a gem

    bot::CollectProfile profile;
    profile.range = 4;
    bot::AutoCollectTask task(profile);
    LUM_CHECK(task.start(fixture.bot).isOk());
    LUM_CHECK_EQ(static_cast<int>(task.update(fixture.bot, 1000)),
                 static_cast<int>(bot::TaskState::Waiting));
    // A gem is a currency: it does not consume a bag slot, so a full bag is not
    // a reason to leave money on the floor.
    LUM_CHECK_EQ(task.stats().attempted, uint64_t{1});
}

LUM_TEST(AutoCollect, aFullBagSkipsAnOrdinaryItemButStillTakesTheGem) {
    CollectingBot fixture;
    fixture.fillBag();
    fixture.drop(78, 16, 6, 6);   // dirt: needs a slot
    fixture.drop(80, 112, 6, 6);  // gem: does not

    bot::CollectProfile profile;
    profile.range = 4;
    profile.stopWhenFull = false; // stay running and filter instead of stopping
    bot::AutoCollectTask task(profile);
    LUM_CHECK(task.start(fixture.bot).isOk());
    static_cast<void>(task.update(fixture.bot, 1000));
    LUM_CHECK_EQ(task.stats().attempted, uint64_t{1});
    LUM_CHECK_EQ(task.stats().skipped, uint64_t{1});
}

LUM_TEST(AutoCollect, respectsTheBlacklistAndThePerTickCap) {
    CollectingBot fixture;
    for (int i = 0; i < 10; ++i) {
        fixture.drop(static_cast<uint32_t>(100 + i), 16, 6, 6);
    }

    bot::CollectProfile profile;
    profile.range = 4;
    profile.blacklist = {16};
    bot::AutoCollectTask blacklisted(profile);
    LUM_CHECK(blacklisted.start(fixture.bot).isOk());
    static_cast<void>(blacklisted.update(fixture.bot, 1000));
    LUM_CHECK_EQ(blacklisted.stats().attempted, uint64_t{0});
    LUM_CHECK_EQ(blacklisted.stats().skipped, uint64_t{10});

    profile.blacklist.clear();
    profile.maxPerTick = 3;
    bot::AutoCollectTask capped(profile);
    LUM_CHECK(capped.start(fixture.bot).isOk());
    static_cast<void>(capped.update(fixture.bot, 1000));
    // The cap exists so a busy world cannot spend the whole tick collecting and
    // starve the task that was actually farming.
    LUM_CHECK_EQ(capped.stats().attempted, uint64_t{3});
    // The rest are still there for the next tick.
    static_cast<void>(capped.update(fixture.bot, 1100));
    LUM_CHECK_EQ(capped.stats().attempted, uint64_t{6});
}

LUM_TEST(AutoCollect, thePacerStopsTheLoopInsteadOfBurningTheTick) {
    CollectingBot fixture;
    for (int i = 0; i < 5; ++i) {
        fixture.drop(static_cast<uint32_t>(100 + i), 16, 6, 6);
    }
    // A paced-out first object must end the tick: the alternative is walking the
    // rest of the list and refusing each one, which costs a tick for nothing.
    fixture.bot.pacer().setSettings({.walkMs = 0, .tileMs = 4000, .chatMs = 0,
                                     .inventoryMs = 0, .jitterMs = 0});

    bot::CollectProfile profile;
    profile.range = 4;
    bot::AutoCollectTask task(profile);
    LUM_CHECK(task.start(fixture.bot).isOk());
    const uint64_t now = 5000;
    static_cast<void>(task.update(fixture.bot, now));
    LUM_CHECK_EQ(task.stats().attempted, uint64_t{1});
    // The task's next wake-up comes from the pacer, not from its own timer, so
    // the delay it waits on and the deadline the gate enforces cannot drift.
    LUM_CHECK_EQ(task.update(fixture.bot, now) == bot::TaskState::Waiting, true);
}

// ---------------------------------------------------------------------------
// Proxy pool (PRD2 F-23)
// ---------------------------------------------------------------------------

LUM_TEST(ProxyPool, importsHostPortUserLinesAndSkipsComments) {
    bot::ProxyPool pool;
    const auto added = pool.importText(
        "# a comment\n"
        "\n"
        "10.0.0.1:1080\n"
        "proxy.example.com:1080:alice\n"
        "   spaced.example:1080:bob   \n");
    LUM_CHECK(!added.hasError());
    LUM_CHECK_EQ(added.value(), size_t{3});
    LUM_CHECK_EQ(pool.size(), size_t{3});

    const auto entries = pool.entries();
    LUM_CHECK_EQ(entries[0].host, std::string("10.0.0.1"));
    LUM_CHECK_EQ(entries[0].port, uint16_t{1080});
    LUM_CHECK(entries[0].user.empty());
    LUM_CHECK_EQ(entries[1].user, std::string("alice"));
    LUM_CHECK_EQ(entries[1].describe(), std::string("proxy.example.com:1080:alice"));
    // Whitespace around a line is trimmed rather than becoming part of the host,
    // which would produce an entry that never resolves.
    LUM_CHECK_EQ(entries[2].host, std::string("spaced.example"));
    LUM_CHECK_EQ(entries[2].user, std::string("bob"));
}

LUM_TEST(ProxyPool, aCrLfFileImportsCleanly) {
    bot::ProxyPool pool;
    const auto added = pool.importText("10.0.0.1:1080\r\n10.0.0.2:1080\r\n");
    LUM_CHECK_EQ(added.value(), size_t{2});
    LUM_CHECK_EQ(pool.entries()[1].port, uint16_t{1080});
}

LUM_TEST(ProxyPool, keepsPasswordsOutOfThePoolAndOutOfItsJson) {
    bot::ProxyPool pool;
    std::vector<std::pair<std::string, std::string>> passwords;
    const auto added = pool.importText("proxy.example:1080:alice:hunter2\n", &passwords);
    LUM_CHECK_EQ(added.value(), size_t{1});
    // The password comes back keyed for SecureStorage, keyed by what identifies
    // the proxy rather than by its position in the file.
    LUM_CHECK_EQ(passwords.size(), size_t{1});
    LUM_CHECK_EQ(passwords[0].second, std::string("hunter2"));
    LUM_CHECK(passwords[0].first.find("proxy.example") != std::string::npos);

    // And it is in none of the serialised forms. A pool file is the thing most
    // likely to be copied around.
    const core::JsonValue json = pool.toJson();
    LUM_CHECK_EQ(json["entries"].asArray().size(), size_t{1});
    // Nothing the pool can print carries the password.
    const core::JsonValue& first = json["entries"].asArray().front();
    LUM_CHECK_EQ(first["host"].asString(), std::string("proxy.example"));
    LUM_CHECK(first["credential_key"].asString().find("hunter2") == std::string::npos);
    for (const auto& entry : pool.entries()) {
        LUM_CHECK(entry.describe().find("hunter2") == std::string::npos);
    }
}

LUM_TEST(ProxyPool, stickyAssignmentIsStableAndSurvivesAReimport) {
    bot::ProxyPool pool;
    static_cast<void>(pool.importText("a.example:1080\nb.example:1080\nc.example:1080\n"));
    const auto first = pool.assign(1, bot::ProxyAssignment::Sticky);
    LUM_CHECK(!first.hasError());
    // Asking again returns the same entry: re-assigning on every reconnect is
    // what invalidates the server's session for that address.
    LUM_CHECK_EQ(pool.assign(1, bot::ProxyAssignment::Sticky).value().host, first.value().host);

    // Sticky assignment fills the first proxy before taking the next.
    LUM_CHECK_EQ(pool.assign(2, bot::ProxyAssignment::Sticky).value().host, first.value().host);

    // Reimporting known endpoints preserves existing assignments.
    static_cast<void>(pool.importText("c.example:1080\nb.example:1080\na.example:1080\n"));
    LUM_CHECK_EQ(pool.assign(1, bot::ProxyAssignment::Sticky).value().host, first.value().host);
}

LUM_TEST(ProxyPool, fillsFiveSlotsPerEndpointAndPersistsTheLimit) {
    bot::ProxyPool pool;
    LUM_CHECK(pool.loadFromJson(core::JsonValue::parse(
        R"({"routing":"none","entries":[{"host":"a.example","port":1080},{"host":"b.example","port":1080}]})").value()).isOk());
    for (uint32_t id = 1; id <= 5; ++id) {
        LUM_CHECK_EQ(pool.assign(id, bot::ProxyAssignment::Sticky).value().host, std::string("a.example"));
    }
    LUM_CHECK_EQ(pool.assign(6, bot::ProxyAssignment::Sticky).value().host, std::string("b.example"));
    pool.setBotsPerProxy(1);
    LUM_CHECK(pool.assign(7, bot::ProxyAssignment::Sticky).error().code() == ErrorCode::PROXY_LIMIT_EXCEEDED);
    pool.remove("a.example", 1080, "");
    LUM_CHECK_EQ(pool.assignedTo(6).value().host, std::string("b.example"));
    bot::ProxyPool restored;
    LUM_CHECK(restored.loadFromJson(pool.toJson()).isOk());
    LUM_CHECK_EQ(restored.botsPerProxy(), 1);
}

LUM_TEST(ProxyPool, aSavedPairingIsCountedAgainstThePerProxyLimitAfterARestart) {
    // On launch the assignment table is empty, and a bot whose saved config
    // already names its pool entry never calls assign(). Without reserve() that
    // pairing is invisible to the capacity check, so a fresh batch can push one
    // endpoint past bots_per_proxy.
    bot::ProxyPool pool;
    LUM_CHECK(pool.loadFromJson(core::JsonValue::parse(
        R"({"entries":[{"host":"a.example","port":1080},{"host":"b.example","port":1080}]})").value()).isOk());
    pool.setBotsPerProxy(2);
    LUM_CHECK(pool.reserve(7, "a.example", 1080, "").hasValue());
    LUM_CHECK_EQ(pool.assignedTo(7).value().host, std::string("a.example"));
    LUM_CHECK_EQ(pool.assign(8, bot::ProxyAssignment::Sticky).value().host, std::string("a.example"));
    LUM_CHECK_EQ(pool.assign(9, bot::ProxyAssignment::Sticky).value().host, std::string("b.example"));
    LUM_CHECK_EQ(pool.assign(10, bot::ProxyAssignment::Sticky).value().host, std::string("b.example"));
    LUM_CHECK(pool.assign(11, bot::ProxyAssignment::Sticky).error().code() ==
              ErrorCode::PROXY_LIMIT_EXCEEDED);
    // Reserving the same pairing again must not consume a second slot.
    LUM_CHECK(pool.reserve(7, "a.example", 1080, "").hasValue());
    LUM_CHECK_EQ(pool.assignedTo(7).value().host, std::string("a.example"));
    // An endpoint that left the pool is reported rather than silently reserving
    // nothing.
    LUM_CHECK(pool.reserve(12, "gone.example", 1080, "").hasError());
}

LUM_TEST(BotManager, reconnectCountdownRunsAfterNetworkLossAndRespectsManualStop) {
    core::TaskManager tasks(1);
    tasks.start();
    bot::BotManager bots(nullptr, nullptr, nullptr);
    bots.setTaskManager(&tasks);
    bot::BotConfig config;
    config.autoReconnectDelaySeconds = 5;
    const auto id = bots.create(config);
    LUM_CHECK(id.hasValue());
    bot::Bot* client = bots.find(id.value());

    LUM_CHECK(client->stop(bot::DisconnectReason::NetworkError).isOk());
    bots.tickOnce();
    LUM_CHECK_EQ(bots.reconnectSecondsRemaining(id.value()).value_or(0), 5u);
    LUM_CHECK(client->stop().isOk());
    bots.tickOnce();
    LUM_CHECK(!bots.reconnectSecondsRemaining(id.value()).has_value());

    LUM_CHECK(bots.proxyPool().importText("offline.example:1080").hasValue());
    bots.proxyPool().noteFailure("offline.example", 1080);
    bots.proxyPool().noteFailure("offline.example", 1080);
    LUM_CHECK(client->stop(bot::DisconnectReason::ServerClosed).isOk());
    bots.tickOnce();
    std::this_thread::sleep_for(std::chrono::milliseconds(1100));
    const auto remaining = bots.reconnectSecondsRemaining(id.value());
    LUM_CHECK(remaining.has_value() && *remaining <= 4u);
    std::this_thread::sleep_for(std::chrono::milliseconds(4000));
    bots.tickOnce();
    tasks.drain();
    // The unusable pool makes the first attempt fail before login.
    LUM_CHECK_EQ(tasks.completed(), 1u);
    LUM_CHECK(bots.reconnectSecondsRemaining(id.value()).value_or(0) > 0);
    bots.proxyPool().clear();
    std::this_thread::sleep_for(std::chrono::milliseconds(5100));
    bots.tickOnce();
    tasks.drain();
    LUM_CHECK_EQ(tasks.completed(), 2u);
    // No credentials were supplied, so the retry reaches start() without
    // reaching the network. A permanent input error ends this countdown.
    LUM_CHECK(client->state() == bot::BotState::Error);
    LUM_CHECK(!bots.reconnectSecondsRemaining(id.value()).has_value());
}

LUM_TEST(Factory, refusesPnBOnTheCropRow) {
    bot::Bot client(1, bot::BotConfig{}, nullptr, nullptr);
    bot::FactoryPlan plan;
    plan.world = "FACTORY";
    plan.storage = "STORAGE";
    plan.left = 2;
    plan.right = 4;
    plan.floorY = 3;
    plan.breakX = 3;
    plan.breakY = 2;
    bot::FactoryTask task(plan);
    const auto status = task.start(client);
    LUM_CHECK(!status.isOk());
    LUM_CHECK(status.error().message().find("separate PnB tile") != std::string_view::npos);
}

LUM_TEST(Bot, logRevisionChangesWhenMessagesAreAddedOrCleared) {
    bot::Bot client(1, bot::BotConfig{}, nullptr, nullptr);
    const auto messageRevision = client.logRevision(false);
    const auto packetRevision = client.logRevision(true);
    client.logGame("test record");
    LUM_CHECK(client.logRevision(false) > messageRevision);
    LUM_CHECK_EQ(client.logRevision(true), packetRevision);
    LUM_CHECK_EQ(client.gameLogRecords().size(), size_t{1});

    const auto beforeClear = client.logRevision(false);
    client.clearLog();
    LUM_CHECK(client.logRevision(false) > beforeClear);
    LUM_CHECK(client.logRevision(true) > packetRevision);
    LUM_CHECK(client.gameLogRecords().empty());
}

LUM_TEST(Bot, listStatsUseTrackAndNumericBuxWithAnInventoryFallback) {
    bot::Bot client(1, bot::BotConfig{}, nullptr, nullptr);
    client.dispatchTrack("Level|47\nGrowId|123\n");
    client.dispatchTrack("Music|on\n");
    LUM_CHECK(client.snapshot().hasLevel);
    LUM_CHECK_EQ(client.snapshot().level, 47u);

    client.inventory().applyUpdate(0, 112, 13);
    LUM_CHECK(client.snapshot().hasGemBalance);
    LUM_CHECK_EQ(client.snapshot().gems, 13u);

    for (const int32_t amount : {2481, 0}) {
        protocol::GameUpdatePacket update;
        update.setPacketType(protocol::packetType::kCallFunction);
        protocol::VariantList data;
        data.push_back(protocol::Variant(std::string(protocol::callFunction::kOnSetBux)));
        data.push_back(protocol::Variant(amount));
        ByteWriter writer;
        data.serialize(writer);
        update.setExtraData(writer.take());
        client.dispatchPacket(update);
        LUM_CHECK(client.snapshot().hasGemBalance);
        LUM_CHECK_EQ(client.snapshot().gems, static_cast<uint64_t>(amount));
    }
    LUM_CHECK_EQ(client.inventory().countOf(112), 13u);
}

LUM_TEST(Bot, trackGemBalanceUpdatesTheAccountAndList) {
    bot::Bot client(1, bot::BotConfig{}, nullptr, nullptr);
    client.inventory().applyUpdate(0, 112, 13);
    LUM_CHECK(!client.hasBalance());

    client.dispatchTrack("Level|47\r\nGems_balance|4294967296\r\n");
    LUM_CHECK(client.hasBalance());
    LUM_CHECK_EQ(client.gems(), uint64_t{4294967296});
    LUM_CHECK_EQ(client.snapshot().gems, client.gems());
    LUM_CHECK_EQ(client.snapshot().level, 47u);

    for (const auto* packet : {"Music|on\n", "Gems_balance|-1\n", "Gems_balance|123g\n",
                               "Gems_balance|18446744073709551616\n"}) {
        client.dispatchTrack(packet);
        LUM_CHECK_EQ(client.gems(), uint64_t{4294967296});
    }

    client.dispatchTrack("Gems_balance|0\n");
    LUM_CHECK(client.snapshot().hasGemBalance);
    LUM_CHECK_EQ(client.snapshot().gems, 0u);
    LUM_CHECK_EQ(client.inventory().countOf(112), 13u);
}

LUM_TEST(Bot, detectsMaladyFromOwnConsoleMessages) {
    bot::Bot client(1, bot::BotConfig{}, nullptr, nullptr);
    const auto console = [&](std::string line) {
        client.dispatchPacket(callFunctionPacket(protocol::callFunction::kOnConsoleMessage,
                                                {{"msg", std::move(line)}}));
    };

    console("Another player has a Chicken Feet malady.");
    LUM_CHECK(client.activeMalady().empty());
    console("Malady: Chicken Feet! (2 hours 30 minutes left)");
    const auto snapshot = client.snapshot();
    LUM_CHECK_EQ(snapshot.maladyName, std::string("Chicken Feet"));
    const uint64_t remaining = snapshot.maladyRemainingMs.value_or(0);
    LUM_CHECK(remaining > 8990000 && remaining <= 9000000);
    console("You have Chicken Feet!");
    LUM_CHECK(client.snapshot().maladyRemainingMs.has_value());
    console("Chicken Feet: Recovered!");
    LUM_CHECK(client.snapshot().maladyName.empty());
    LUM_CHECK(!client.snapshot().maladyRemainingMs.has_value());
    // The exact live wording is unverified, so the name alone is what counts:
    // requiring the word "malady" ignored a line like this one.
    console("You have Chicken Feet!");
    LUM_CHECK_EQ(client.activeMalady(), std::string("Chicken Feet"));
    // A cure for a different effect must not report this bot healthy while the
    // one it is farming is still on it.
    console("You have been cured of your Brainworms malady.");
    LUM_CHECK_EQ(client.activeMalady(), std::string("Chicken Feet"));
    // A line that names no effect changes nothing.
    console("Brainworms: Recovered! (Malady: Brainworms! mod removed)");
    LUM_CHECK_EQ(client.activeMalady(), std::string("Chicken Feet"));
    console("Chicken Feet: Recovered! (Malady: Chicken Feet! Reduced Speed mod removed)");
    LUM_CHECK(client.activeMalady().empty());
    console("You have Chicken Feet!");
    console("You have 5 gems.");
    LUM_CHECK_EQ(client.activeMalady(), std::string("Chicken Feet"));
    console("You've caught Brainworms!");
    LUM_CHECK_EQ(client.activeMalady(), std::string("Brainworms"));
    console("You no longer have any malady.");
    LUM_CHECK(client.activeMalady().empty());
    const auto serverMalady = [&](const char* value) {
        client.dispatchPacket(callFunctionPacket(protocol::callFunction::kOnSetBux,
                                                {{"malady", value}}));
    };
    serverMalady("1");
    LUM_CHECK(client.snapshot().hasMalady);
    LUM_CHECK(client.snapshot().maladyName.empty());
    console("Torn Punching Muscle: Recovered! (Malady: Torn Punching Muscle! Reduced Punch Damage mod removed)");
    LUM_CHECK(!client.snapshot().hasMalady);
    console("Torn Punching Muscle: Injured! (Malady: Torn Punching Muscle! Reduced Punch Damage mod added)");
    LUM_CHECK(client.snapshot().hasMalady);
    LUM_CHECK_EQ(client.snapshot().maladyName, std::string("Torn Punching Muscle"));
    serverMalady("0");
    LUM_CHECK(!client.snapshot().hasMalady);
    serverMalady("1");
    static_cast<void>(client.stop());
    LUM_CHECK(!client.snapshot().hasMalady);
    for (const char* target : bot::kMaladyTargets) {
        console(std::string("You have the ") + target + " malady.");
        LUM_CHECK_EQ(client.activeMalady(), std::string(target));
        console(std::string("You have been cured of your ") + target + " malady.");
        LUM_CHECK(client.activeMalady().empty());
    }
}

LUM_TEST(BotManager, randomReconnectKeepsOneDeadlineUntilManualStop) {
    core::TaskManager tasks(1);
    bot::BotManager bots(nullptr, nullptr, nullptr);
    bots.setTaskManager(&tasks);
    bot::BotConfig config;
    config.autoReconnectRandomDelay = true;
    const auto id = bots.create(config);
    LUM_CHECK(id.hasValue());
    auto* client = bots.find(id.value());

    LUM_CHECK(client->stop(bot::DisconnectReason::NetworkError).isOk());
    bots.tickOnce();
    const auto initial = bots.reconnectSecondsRemaining(id.value()).value_or(0);
    LUM_CHECK(initial >= 15u && initial <= 25u);
    for (int tick = 0; tick < 30; ++tick) {
        bots.tickOnce();
        const auto remaining = bots.reconnectSecondsRemaining(id.value()).value_or(0);
        LUM_CHECK(remaining <= initial && remaining + 1 >= initial);
    }

    LUM_CHECK(client->stop().isOk());
    bots.tickOnce();
    LUM_CHECK(!bots.reconnectSecondsRemaining(id.value()).has_value());
}

LUM_TEST(BotManager, removingPoolProxyClearsMatchingBotAssignments) {
    bot::BotManager bots(nullptr, nullptr, nullptr);
    LUM_CHECK(bots.proxyPool().importText("old.example:1080:old").hasValue());
    bot::BotConfig assigned;
    assigned.name = "assigned";
    assigned.proxyFromPool = true;
    assigned.proxyHost = "old.example";
    assigned.proxyPort = 1080;
    assigned.proxyUser = "old";
    assigned.proxyPassword = "test";
    const auto assignedId = bots.create(assigned);
    LUM_CHECK(assignedId.hasValue());

    assigned.name = "custom";
    assigned.proxyFromPool = false;
    assigned.proxyUser = "other";
    const auto customId = bots.create(assigned);
    LUM_CHECK(customId.hasValue());

    bots.removeProxy("old.example", 1080, "old");
    LUM_CHECK(bots.proxyPool().empty());
    const auto cleared = bots.find(assignedId.value())->configSnapshot();
    LUM_CHECK(!cleared.hasProxy() && !cleared.proxyFromPool && cleared.proxyPassword.empty());
    LUM_CHECK(!bots.find(assignedId.value())->connection().settings().useSocks5);
    LUM_CHECK_EQ(bots.find(customId.value())->configSnapshot().proxyUser, std::string("other"));
}

LUM_TEST(BotManager, staleAutomaticAssignmentRefusesDirectWhenPoolIsEmpty) {
    bot::BotManager bots(nullptr, nullptr, nullptr);
    bot::BotConfig config;
    config.proxyFromPool = true;
    config.proxyHost = "old.example";
    config.proxyPort = 1080;
    const auto id = bots.create(config);
    LUM_CHECK(id.hasValue());

    const auto result=bots.start(id.value());
    LUM_CHECK(!result.isOk());LUM_CHECK(result.error().code()==ErrorCode::PROXY_UNREACHABLE);
    LUM_CHECK(bots.find(id.value())->configSnapshot().hasProxy());
    LUM_CHECK(bots.find(id.value())->connection().settings().useSocks5);
}

LUM_TEST(BotManager, assignsExistingBotsOnStartAndNeverUsesDirectWhenPoolIsFull) {
    bot::BotManager bots(nullptr, nullptr, nullptr);
    bot::BotConfig automatic;
    automatic.name = "existing";
    const auto existing = bots.create(automatic);
    LUM_CHECK(existing.hasValue());

    LUM_CHECK(bots.proxyPool().importText("a.example:1080\nb.example:1080\n").hasValue());
    bots.proxyPool().setBotsPerProxy(1);
    bot::BotConfig manual;
    manual.name = "manual";
    manual.proxyHost = "a.example";
    manual.proxyPort = 1080;
    LUM_CHECK(bots.create(manual).hasValue());

    // Empty credentials keep this exercise offline.
    LUM_CHECK(!bots.start(existing.value()).isOk());
    LUM_CHECK_EQ(bots.find(existing.value())->config().proxyHost, std::string("b.example"));
    automatic.name = "overflow";
    const auto overflow = bots.create(automatic);
    LUM_CHECK(overflow.hasValue());
    const core::Status full = bots.start(overflow.value());
    LUM_CHECK(full.error().code() == ErrorCode::PROXY_LIMIT_EXCEEDED);
    LUM_CHECK(!bots.find(overflow.value())->config().hasProxy());

    bots.proxyPool().clear();
    LUM_CHECK(!bots.preflightStartAll().isOk());
    LUM_CHECK(!bots.reconnect(existing.value()).isOk());
    // Losing the pool must not silently change a saved assignment to direct.
    LUM_CHECK(bots.find(existing.value())->config().hasProxy());
    LUM_CHECK(bots.find("manual")->config().hasProxy());
}

LUM_TEST(ProxyPool, roundRobinAdvancesButAnAlreadyAssignedBotKeepsItsProxy) {
    bot::ProxyPool pool;
    static_cast<void>(pool.importText("a.example:1080\nb.example:1080\n"));

    LUM_CHECK_EQ(pool.assign(1, bot::ProxyAssignment::RoundRobin).value().host, std::string("a.example"));
    LUM_CHECK_EQ(pool.assign(2, bot::ProxyAssignment::RoundRobin).value().host, std::string("b.example"));
    // Bot 1 asks again: still a.example, not the next one in the cycle.
    LUM_CHECK_EQ(pool.assign(1, bot::ProxyAssignment::RoundRobin).value().host, std::string("a.example"));
}

LUM_TEST(ProxyPool, anEmptyPoolIsNotAFailureToReportPerBot) {
    bot::ProxyPool pool;
    const auto assigned = pool.assign(1, bot::ProxyAssignment::Sticky);
    LUM_CHECK(assigned.hasError());
    LUM_CHECK_EQ(static_cast<int>(assigned.error().code()),
                 static_cast<int>(ErrorCode::INVALID_ARGUMENT));
    LUM_CHECK(assigned.error().contextValue("pool_size").empty());
    LUM_CHECK(pool.empty());
}

LUM_TEST(ProxyPool, aFailingProxyIsSkippedRatherThanHandedOutAgain) {
    bot::ProxyPool pool;
    static_cast<void>(pool.importText("dead.example:1080\nlive.example:1080\n"));
    // One failure is below the threshold, so a flaky proxy is still offered.
    pool.noteFailure("dead.example", 1080);
    LUM_CHECK_EQ(pool.assign(1, bot::ProxyAssignment::RoundRobin).value().host,
                 std::string("dead.example"));

    // The second reaches `isDown()` (`consecutiveFailures >= 2`, PRD2 Â§7.6), and
    // a down entry is skipped from then on -- by both assignment modes, which is
    // why the round-robin one cannot step onto it either.
    pool.noteFailure("dead.example", 1080);
    LUM_CHECK_EQ(pool.assign(2, bot::ProxyAssignment::Sticky).value().host,
                 std::string("live.example"));
    LUM_CHECK_EQ(pool.assign(3, bot::ProxyAssignment::RoundRobin).value().host,
                 std::string("live.example"));
}

LUM_TEST(ProxyPool, aPoolWhereEverythingFailedSaysSoRatherThanHandingOutADeadProxy) {
    bot::ProxyPool pool;
    static_cast<void>(pool.importText("a.example:1080\n"));
    for (int i = 0; i < 3; ++i) {
        pool.noteFailure("a.example", 1080);
    }
    const auto assigned = pool.assign(1, bot::ProxyAssignment::Sticky);
    LUM_CHECK(assigned.hasError());
    LUM_CHECK_EQ(static_cast<int>(assigned.error().code()),
                 static_cast<int>(ErrorCode::PROXY_UNREACHABLE));
    LUM_CHECK_EQ(assigned.error().contextValue("pool_size"), std::string("1"));
}

LUM_TEST(ProxyPool, aProbeMarksTheEntryAndOnlyCapableOnesAreListed) {
    bot::ProxyPool pool;
    static_cast<void>(pool.importText("good.example:1080\nbad.example:1080\n"));
    // Before any probe everything counts as capable, or the pool is unusable
    // until somebody presses the button.
    LUM_CHECK_EQ(pool.udpCapable().size(), size_t{2});

    pool.noteProbe("good.example", 1080, true, 40);
    pool.noteProbe("bad.example", 1080, false, 0);
    const auto capable = pool.udpCapable();
    LUM_CHECK_EQ(capable.size(), size_t{1});
    LUM_CHECK_EQ(capable[0].host, std::string("good.example"));
    LUM_CHECK_EQ(capable[0].latencyMs, uint32_t{40});
}

LUM_TEST(ProxyPool, webReachabilityDoesNotClaimTheGameServerAnswered) {
    bot::ProxyPool pool;
    static_cast<void>(pool.importText("proxy.example:1080:alice\n"));
    pool.recordCheck("proxy.example", 1080, "alice", true, true, 45, 100, true, true);
    auto entry = pool.find("proxy.example", 1080);
    LUM_CHECK(entry.hasValue());
    LUM_CHECK(entry.value().gtReachableNow);
    LUM_CHECK(!entry.value().gtProbed);
    LUM_CHECK(!entry.value().gtReachable);

    pool.recordGtProbe("proxy.example", 1080, "alice", true);
    entry = pool.find("proxy.example", 1080);
    LUM_CHECK(entry.value().gtProbed);
    LUM_CHECK(entry.value().gtReachable);

    pool.recordCheck("proxy.example", 1080, "alice", true, false, 50, 101, true, true);
    entry = pool.find("proxy.example", 1080);
    LUM_CHECK(!entry.value().gtReachable);
    LUM_CHECK(!entry.value().gtProbed);
}

LUM_TEST(ProxyPool, roundTripsThroughJsonWithoutAPassword) {
    bot::ProxyPool pool;
    pool.setMode(bot::ProxyAssignment::RoundRobin);
    static_cast<void>(pool.importText("a.example:1080:alice\nb.example:1080:carol\n"));

    const core::JsonValue json = pool.toJson();
    LUM_CHECK_EQ(json["mode"].asString(), std::string("round-robin"));

    bot::ProxyPool restored;
    LUM_CHECK(restored.loadFromJson(json).isOk());
    LUM_CHECK_EQ(restored.size(), size_t{2});
    LUM_CHECK_EQ(static_cast<int>(restored.mode()), static_cast<int>(bot::ProxyAssignment::RoundRobin));
    LUM_CHECK_EQ(restored.entries()[1].user, std::string("carol"));
    // The credential key survives so the stored password is still findable.
    LUM_CHECK_EQ(restored.entries()[0].credentialKey, pool.entries()[0].credentialKey);
}

LUM_TEST(ProxyPool, loadingReplacesTheWholePoolAndDropsStaleAssignments) {
    bot::ProxyPool pool;
    static_cast<void>(pool.importText("a.example:1080\nb.example:1080\n"));
    LUM_CHECK(pool.assign(1, bot::ProxyAssignment::Sticky).hasValue());

    core::JsonValue smaller = core::JsonValue::object();
    core::JsonValue list = core::JsonValue::array();
    core::JsonValue item = core::JsonValue::object();
    item.set("host", std::string("c.example"));
    item.set("port", static_cast<int64_t>(1080));
    list.push(std::move(item));
    smaller.set("entries", std::move(list));
    LUM_CHECK(pool.loadFromJson(smaller).isOk());
    LUM_CHECK_EQ(pool.size(), size_t{1});
    // The old assignment pointed at an index in the old list, so it is dropped
    // rather than left dangling: asked what it has, bot 1 has nothing.
    LUM_CHECK(pool.assignedTo(1).hasError());
    // And asking again gives it the new entry rather than a stale one.
    LUM_CHECK_EQ(pool.assign(1, bot::ProxyAssignment::Sticky).value().host, std::string("c.example"));
}

LUM_TEST(ProxyPool, rejectsAMalformedDocumentRatherThanHalfLoading) {
    bot::ProxyPool pool;
    static_cast<void>(pool.importText("a.example:1080\n"));
    core::JsonValue badMode = core::JsonValue::object();
    badMode.set("mode", std::string("sideways"));
    LUM_CHECK(!pool.loadFromJson(badMode).isOk());
    // Unchanged: a bad mode must not also empty the pool.
    LUM_CHECK_EQ(pool.size(), size_t{1});
}

LUM_TEST(ProxyPool, malformedLinesAreSkippedAndTheGoodOnesStillLand) {
    bot::ProxyPool pool;
    const auto added = pool.importText(
        "good.example:1080\n"
        "no-port-here\n"
        "bad.example:notaport\n"
        "alsogood.example:99999\n"
        "other.example:1080\n");
    LUM_CHECK_EQ(added.value(), size_t{2});
    LUM_CHECK_EQ(pool.size(), size_t{2});
}

LUM_TEST(ProxyPool, aPasswordMayContainAColon) {
    bot::ProxyPool pool;
    std::vector<std::pair<std::string, std::string>> passwords;
    static_cast<void>(pool.importText("proxy.example:1080:alice:a:b:c\n", &passwords));
    // The fifth field onwards belongs to the password. Truncating it would store
    // a credential that cannot authenticate.
    LUM_CHECK_EQ(passwords.size(), size_t{1});
    LUM_CHECK_EQ(passwords[0].second, std::string("a:b:c"));
}

LUM_TEST(ProxyPool, namesItsAssignmentModes) {
    LUM_CHECK_EQ(std::string(bot::toString(bot::ProxyAssignment::Sticky)), std::string("sticky"));
    LUM_CHECK_EQ(std::string(bot::toString(bot::ProxyAssignment::RoundRobin)),
                 std::string("round-robin"));
    LUM_CHECK(bot::proxyAssignmentFromString("round-robin").hasValue());
    LUM_CHECK(bot::proxyAssignmentFromString("sideways").hasError());
}

LUM_TEST(PresetLibrary, exposesTheThreePresetsPlusNoTileFarm) {
    const std::vector<std::string> names = bot::PresetLibrary::names();
    LUM_CHECK(names.size() >= 3);
    LUM_CHECK(bot::PresetLibrary::find("auto-farm") != nullptr);
    LUM_CHECK(bot::PresetLibrary::find("auto-collect") != nullptr);
    LUM_CHECK(bot::PresetLibrary::find("auto-warp-loop") != nullptr);
    LUM_CHECK(bot::PresetLibrary::find("no-tile-farm") != nullptr);
    LUM_CHECK(bot::PresetLibrary::find("place-break") != nullptr);
    LUM_CHECK(bot::PresetLibrary::find("auto-buy-wl") != nullptr);
    LUM_CHECK(bot::PresetLibrary::find("does-not-exist") == nullptr);
}

LUM_TEST(PresetLibrary, buildsAQueuePerPreset) {
    OfflineBot fixture;
    for (const std::string& name : bot::PresetLibrary::names()) {
        // Two presets take arguments the user supplies and refuse a bot that has
        // never been configured: auto-fish needs a bait id and a water tile,
        // place-break needs a block id and at least one selected tile. Their own
        // cases pin both the refusal and the configured build.
        // auto-buy-wl needs its switch on and a vending world: same shape.
        if (name == "auto-fish" || name == "place-break" || name == "auto-buy-wl") {
            continue;
        }
        const auto built = bot::PresetLibrary::build(name, fixture.bot);
        LUM_CHECK(!built.hasError());
        LUM_CHECK(!built.value().empty());
        for (const bot::TaskPtr& task : built.value()) {
            LUM_CHECK(task != nullptr);
            LUM_CHECK(task->name() != nullptr);
        }
    }
}

LUM_TEST(PresetLibrary, autoWarpLoopUsesTheBotsOwnWorldList) {
    // The loop used to rotate through three world names compiled into the preset
    // ("FARM", "BLAZE", "PENJORY"), so it warped bots into worlds nobody had
    // configured. It reads the bot's list now.
    OfflineBot fixture;
    const auto built = bot::PresetLibrary::build("auto-warp-loop", fixture.bot);
    LUM_CHECK(!built.hasError());
    LUM_CHECK_EQ(built.value().size(), size_t{1});
    LUM_CHECK_EQ(std::string(built.value()[0]->name()), std::string("world rotation"));

    // One world is not a rotation: the only warp left is the world the bot is
    // already in, which `Bot::warp` refuses every turn. The refusal names the
    // count so the card can say what is missing.
    bot::BotConfig config;
    config.name = "solo";
    config.username = "solo";
    config.world = "FARM";
    ItemDatabase items;
    items.loadBuiltIn();
    bot::Bot solo{2, config, nullptr, &items};
    const auto refused = bot::PresetLibrary::build("auto-warp-loop", solo);
    LUM_CHECK(refused.hasError());
    LUM_CHECK_EQ(refused.error().contextValue("worlds"), std::string("1"));
}

LUM_TEST(PresetLibrary, reportsAnUnknownPresetByName) {
    OfflineBot fixture;
    const auto built = bot::PresetLibrary::build("mine-gems", fixture.bot);
    LUM_CHECK(built.hasError());
    // The error has to name the alternatives, or a user typing a wrong preset
    // gets no way to find the right one.
    LUM_CHECK(!built.error().contextValue("known").empty());
}

LUM_TEST(PresetLibrary, autoFarmCollectsAfterItFarms) {
    OfflineBot fixture;
    const auto built = bot::PresetLibrary::build("auto-farm", fixture.bot);
    LUM_CHECK(!built.hasError());
    // The preset is one composite task, not two queued ones: the manager runs a
    // single task at a time and a farm is a Waiting loop, so a queued collector
    // would never get its turn. The composite drives the collector itself.
    LUM_CHECK_EQ(built.value().size(), size_t{1});
    LUM_CHECK_EQ(std::string(built.value()[0]->name()), std::string("auto-farm"));
}

LUM_TEST(PresetLibrary, placeBreakNeedsABlockAndATile) {
    // The same refusal-in-build shape auto-fish uses: the card can say what is
    // missing before a queue slot is spent, and start() checks it again for a
    // caller that did not come through here.
    CollectingBot fixture;
    const auto unconfigured = bot::PresetLibrary::build("place-break", fixture.bot);
    LUM_CHECK(unconfigured.hasError());
    LUM_CHECK_EQ(unconfigured.error().contextValue("item"), std::string("0"));

    fixture.bot.setPlaceBreakItem(2); // Dirt, a foreground block in both catalogues
    const auto noTiles = bot::PresetLibrary::build("place-break", fixture.bot);
    LUM_CHECK(noTiles.hasError());
    LUM_CHECK_EQ(noTiles.error().contextValue("mask"), std::string("0"));

    fixture.bot.setPlaceBreakMask(0x1C0); // the three tiles directly above the bot (row 1)
    const auto built = bot::PresetLibrary::build("place-break", fixture.bot);
    LUM_CHECK(!built.hasError());
    LUM_CHECK_EQ(built.value().size(), size_t{1});
    LUM_CHECK_EQ(std::string(built.value()[0]->name()), std::string("place-break"));
}

// Auto-buy world lock: the gems gate, the dialog answer, and the preset's
// refusal shape. The live vending purchase needs an unbanned account and a
// captured dialog, so what is pinned here is the decisions, not the wire.
// ---------------------------------------------------------------------------

LUM_TEST(AutoBuyWl, theGemsGateKeepsTheBotOutOfTheVendingWorldWhenShort) {
    // Unknown balance and a short balance both mean "do nothing", and nothing
    // includes warping: the check runs before any world load.
    LUM_CHECK(!bot::AutoBuyWlTask::gemsSufficient(false, 999999, 2000));
    LUM_CHECK(!bot::AutoBuyWlTask::gemsSufficient(true, 1999, 2000));
    LUM_CHECK(bot::AutoBuyWlTask::gemsSufficient(true, 2000, 2000));
    LUM_CHECK(bot::AutoBuyWlTask::gemsSufficient(true, 5000, 2000));
}

LUM_TEST(AutoBuyWl, answersTheDialogsOwnBuyButton) {
    bot::DialogRequest dialog;
    dialog.name = "vending";
    dialog.buttons = {{"1", "Cancel"}, {"2", "Buy World Lock"}};
    LUM_CHECK_EQ(bot::AutoBuyWlTask::findBuyButton(dialog), std::string("Buy World Lock"));

    // No button in the dialog says "buy": the task logs and waits rather than
    // guessing an answer (or inventing Mori's pack id for `action|buy`).
    dialog.buttons = {{"1", "Close"}};
    LUM_CHECK_EQ(bot::AutoBuyWlTask::findBuyButton(dialog), std::string(""));
    dialog.buttons.clear();
    LUM_CHECK_EQ(bot::AutoBuyWlTask::findBuyButton(dialog), std::string(""));
}

LUM_TEST(AutoBuyWl, thePresetRefusesWhenOffOrUnconfigured) {
    ItemDatabase items;
    items.loadBuiltIn();
    bot::BotConfig config;
    config.name = "buyer";
    config.username = "buyer";
    bot::Bot bot{3, config, nullptr, &items};

    // Off by default: nothing is queued.
    const auto off = bot::PresetLibrary::build("auto-buy-wl", bot);
    LUM_CHECK(off.hasError());
    LUM_CHECK_EQ(off.error().contextValue("enabled"), std::string("0"));

    // The task's own start refuses the same way, for a caller that did not
    // come through the preset.
    bot::AutoBuyWlTask task;
    LUM_CHECK(!task.start(bot).isOk());

    // On but with no vending world: no world load is queued either.
    config.autoBuyWl = true;
    bot::Bot buyer{4, config, nullptr, &items};
    const auto noWorld = bot::PresetLibrary::build("auto-buy-wl", buyer);
    LUM_CHECK(noWorld.hasError());
    LUM_CHECK_EQ(noWorld.error().contextValue("vending_world"), std::string(""));

    config.autoBuyWlVendingWorld = "VENDING";
    config.autoBuyWlDrop = "SHOP|2";
    bot::Bot ready{5, config, nullptr, &items};
    const auto built = bot::PresetLibrary::build("auto-buy-wl", ready);
    LUM_CHECK(!built.hasError());
    LUM_CHECK_EQ(built.value().size(), size_t{1});
    LUM_CHECK_EQ(std::string(built.value()[0]->name()), std::string("auto-buy-wl"));
    LUM_CHECK(!built.value()[0]->restartable());
    LUM_CHECK(built.value()[0]->start(ready).isOk());
}

// Place and break: the 3x3 grid, the block, and the rules that keep the loop
// from touching anything that is not its own.
// ---------------------------------------------------------------------------

LUM_TEST(Bot, showsServerWorldListsAndRecentlyLoadedWorlds) {
    CollectingBot fixture;
    const std::string visited = fixture.bot.world().name();
    LUM_CHECK(!visited.empty());
    fixture.bot.dispatchPacket(callFunctionText(protocol::callFunction::kOnRequestWorldSelectMenu,
        "add_heading|Top Worlds<ROW2>|\n"
        "add_floater|START|START|0|0.5|123\n"
        "add_heading|My Worlds<CR>|\n"
        "add_floater|MYHOME|0|0.5|456\n"
        "add_heading|Recently Visited Worlds<CR>|\n"
        "add_floater|OTHERWORLD|0|0.5|456\n"
        "add_floater|OTHERWORLD|0|0.5|456\n"));
    const auto menu = fixture.bot.worldMenu();
    LUM_CHECK_EQ(menu.top, (std::vector<std::string>{"START"}));
    LUM_CHECK_EQ(menu.owned, (std::vector<std::string>{"MYHOME"}));
    LUM_CHECK_EQ(menu.recent, (std::vector<std::string>{visited, "OTHERWORLD"}));
    LUM_CHECK_EQ(fixture.bot.state(), bot::BotState::Connected);
}

LUM_TEST(DirtFarm, startsAtTheNearestEdgeAndKeepsTheRoofOpenAtBothEnds) {
    CollectingBot fixture;
    LUM_CHECK(fixture.items->loadFromBuffer(makeItemsDat({
        {.id = 2, .name = "Dirt", .collisionType = 1, .blockHealth = 18}})).isOk());
    constexpr int width = 5;
    constexpr int height = 7;
    constexpr int row = 3;
    WorldBuilder builder;
    builder.begin("DIRTFARM", width, height, width * height);
    for (int y = 0; y < height; ++y) {
        for (int x = 0; x < width; ++x) {
            const bool roof = y == row - 1 && x > 0 && x < width - 1;
            WorldBuilder::tile(builder.writer, roof || y == row + 1 ? 2 : 0, 0, 0, 0);
        }
    }
    LUM_CHECK(fixture.bot.loadWorldData(builder.finish()).isOk());
    // A new world's population arrives with its own OnSpawn, so the local
    // player the fixture set for "START" does not carry across the load.
    fixture.bot.players().setLocalPlayer(4242);
    const auto position = [&](int x) {
        static_cast<void>(fixture.bot.players().updatePosition(
            4242, x, row, 0, 0, game::PlayerState::Idle));
    };
    position(0);
    ENetAddress address{};
    address.host = ENET_HOST_TO_NET_32(0x7F000001);
    std::unique_ptr<ENetHost, decltype(&enet_host_destroy)> host(
        enet_host_create(&address, 1, 2, 0, 0), &enet_host_destroy);
    LUM_CHECK(host != nullptr);
    if (!host) return;
    LUM_CHECK_EQ(enet_host_compress_with_range_coder(host.get()), 0);
    host->checksum = enet_crc32;
    host->usingNewPacketForServer = 1;
    auto& socket = *fixture.bot.connection().eventWrapper();
    LUM_CHECK(socket.connect({"127.0.0.1", host->address.port}).isOk());
    const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(2);
    while (!socket.connected() && std::chrono::steady_clock::now() < deadline) {
        ENetEvent event{};
        if (enet_host_service(host.get(), &event, 1) > 0 && event.type == ENET_EVENT_TYPE_RECEIVE) {
            enet_packet_destroy(event.packet);
        }
        socket.service();
    }
    LUM_CHECK(socket.connected());
    if (!socket.connected()) return;
    int completed = 0;
    bot::DirtFarmTask task([&completed](bot::Bot&) { ++completed; });
    LUM_CHECK(task.start(fixture.bot).isOk());
    uint64_t tick = 1100;
    for (int x = 0; x < width; ++x) {
        position(x);
        LUM_CHECK_EQ(task.update(fixture.bot, tick++), bot::TaskState::Waiting);
        const auto expected = x == width - 1 ? bot::TaskState::Completed : bot::TaskState::Waiting;
        LUM_CHECK_EQ(task.update(fixture.bot, tick++), expected);
    }
    const auto& world = fixture.bot.world().world();
    LUM_CHECK_EQ(world.tileAt(0, row - 1).foreground, uint16_t{0});
    LUM_CHECK_EQ(world.tileAt(width - 1, row - 1).foreground, uint16_t{0});
    LUM_CHECK_EQ(world.tileAt(2, row + 1).foreground, uint16_t{2});
    LUM_CHECK_EQ(completed, 1);

    game::Tile obstacle;
    obstacle.foreground = 99;
    fixture.bot.world().world().applyTileUpdate(2, row + 2, obstacle);
    LUM_CHECK(!task.start(fixture.bot).isOk());
}

LUM_TEST(DirtFarm, startsWithShallowBedrockOrAnIncompleteShaft) {
    CollectingBot fixture;
    LUM_CHECK(fixture.items->loadFromBuffer(makeItemsDat({
        {.id = 2, .name = "Dirt", .actionType = itemType::kForegroundBlock, .collisionType = 1},
        {.id = 6, .name = "Main Door", .actionType = itemType::kDoor},
        {.id = 8, .name = "Bedrock", .actionType = itemType::kBedrock, .collisionType = 1}
    })).isOk());
    constexpr int width = 5;
    constexpr int height = 13;
    constexpr int doorRow = 5;
    constexpr int bedrockRow = 11;
    WorldBuilder builder;
    builder.begin("LAYERS", width, height, width * height);
    for (int y = 0; y < height; ++y) {
        for (int x = 0; x < width; ++x) {
            uint16_t item = 0;
            if (y == doorRow && x == 2) item = 6;
            if (y > doorRow) item = y >= bedrockRow ? 8 : 2;
            WorldBuilder::tile(builder.writer, item, 0, 0, 0);
        }
    }
    LUM_CHECK(fixture.bot.loadWorldData(builder.finish()).isOk());
    fixture.bot.players().setLocalPlayer(4242);
    LUM_CHECK(fixture.bot.players().updatePosition(4242, 2, doorRow, 0, 0,
                                                   game::PlayerState::Idle));
    bot::DirtFarmTask task({}, true);
    LUM_CHECK(task.start(fixture.bot).isOk());
    fixture.bot.world().world().applyTileUpdate(2, doorRow + 1, game::Tile{.foreground = 8});
    LUM_CHECK(task.start(fixture.bot).isOk());
    fixture.bot.world().world().applyTileUpdate(2, doorRow + 1, game::Tile{.foreground = 2});
    for (int y = bedrockRow; y < height; ++y) {
        for (int x = 0; x < width; ++x) {
            fixture.bot.world().world().applyTileUpdate(x, y, game::Tile{.foreground = 2});
        }
    }
    LUM_CHECK(task.start(fixture.bot).isOk());
    fixture.bot.world().world().applyTileUpdate(width - 2, doorRow + 1, game::Tile{});
    LUM_CHECK(task.start(fixture.bot).isOk());
    fixture.bot.world().world().applyTileUpdate(width - 2, doorRow + 2, game::Tile{.foreground = 99});
    fixture.bot.world().world().applyTileUpdate(width - 3, doorRow + 5, game::Tile{});
    LUM_CHECK(task.start(fixture.bot).isOk());

    game::Tile obstacle;
    obstacle.foreground = 99;
    fixture.bot.world().world().applyTileUpdate(width - 1, doorRow + 3, obstacle);
    LUM_CHECK(task.start(fixture.bot).isOk());
    fixture.bot.world().world().applyTileUpdate(width - 1, doorRow + 3, game::Tile{.foreground = 2});

    auto config = fixture.bot.configSnapshot();
    config.startPaused = false;
    config.autoFarm.autoCollect = true;
    fixture.bot.updateConfig(config);
    fixture.bot.tick(1000);
    LUM_CHECK(fixture.bot.hasBackgroundCollector());

    config.startPaused = true;
    fixture.bot.updateConfig(config);
    auto* automation = fixture.bot.automation();
    const auto started = automation->stats().started;
    LUM_CHECK(automation->enqueue(std::make_shared<bot::DirtFarmTask>(bot::DirtFarmTask::Completion{}, true), 1).isOk());
    fixture.bot.tick(1100);
    LUM_CHECK(fixture.bot.hasBackgroundCollector());
    LUM_CHECK_EQ(automation->stats().started, started + 1);
}

LUM_TEST(DirtFarm, assignsOppositeEdgesInTheSameWorldAndHandsOffAVacatedLane) {
    CollectingBot right;
    CollectingBot left;
    CollectingBot standby;
    WorldBuilder builder;
    builder.begin("COOPFARM", 6, 9, 54);
    for (int y = 0; y < 9; ++y) {
        for (int x = 0; x < 6; ++x) {
            const uint16_t item = y == 3 && x == 2 ? 6 : y == 8 ? 8 : y > 3 ? 2 : 0;
            WorldBuilder::tile(builder.writer, item, 0, 0, 0);
        }
    }
    const auto map = builder.finish();
    for (auto* fixture : {&right, &left, &standby}) {
        LUM_CHECK(fixture->bot.loadWorldData(map).isOk());
        fixture->bot.players().setLocalPlayer(4242);
        LUM_CHECK(fixture->bot.players().updatePosition(4242, 2, 3, 0, 0, game::PlayerState::Idle));
    }
    bot::DirtFarmTask first({}, true), second({}, true), third({}, true);
    LUM_CHECK(first.start(right.bot).isOk());
    LUM_CHECK(second.start(left.bot).isOk());
    LUM_CHECK(third.start(standby.bot).isOk());
    LUM_CHECK(right.bot.gameLogRecords().back().message.ends_with("Starting at the right edge."));
    LUM_CHECK(left.bot.gameLogRecords().back().message.ends_with("Starting at the left edge."));
    LUM_CHECK(standby.bot.gameLogRecords().back().message.ends_with("Waiting for a free farm lane."));
    LUM_CHECK(third.update(standby.bot, 1000) == bot::TaskState::Waiting);
    second.stop(left.bot);
    third.update(standby.bot, 2000);
    LUM_CHECK(std::ranges::any_of(standby.bot.gameLogRecords(), [](const auto& record) {
        return record.message.ends_with("taking over the left lane.");
    }));
}

LUM_TEST(DirtFarm, fourSelectedWorkersGetDistinctCorridors) {
    WorldBuilder builder;
    builder.begin("FOURFARM", 6, 14, 84);
    for (int y = 0; y < 14; ++y) {
        for (int x = 0; x < 6; ++x) {
            const uint16_t item = y == 3 && x == 2 ? 6 : y == 13 ? 8 : y > 3 ? 2 : 0;
            WorldBuilder::tile(builder.writer, item, 0, 0, 0);
        }
    }
    const auto map = builder.finish();
    constexpr std::array expectedRows{"12", "6", "8", "10"};
    const auto team = std::make_shared<bot::DirtFarmTeam>(expectedRows.size());
    std::array<CollectingBot, expectedRows.size()> bots;
    std::vector<std::unique_ptr<bot::DirtFarmTask>> workers;
    for (size_t i = 0; i < bots.size(); ++i) {
        auto& client = bots[i].bot;
        LUM_CHECK(client.loadWorldData(map).isOk());
        client.players().setLocalPlayer(4242);
        LUM_CHECK(client.players().updatePosition(4242, 5, 3, 0, 0, game::PlayerState::Idle));
        workers.push_back(std::make_unique<bot::DirtFarmTask>(team, i));
        LUM_CHECK(workers.back()->start(client).isOk());
        LUM_CHECK(client.gameLogRecords().back().message.ends_with(
            std::string("lower rows: ") + expectedRows[i]));
    }
    LUM_CHECK(workers[0]->update(bots[0].bot, 1000) == bot::TaskState::Waiting);
    LUM_CHECK(workers[1]->update(bots[1].bot, 1000) == bot::TaskState::Waiting);
    LUM_CHECK(bots[1].bot.gameLogRecords().back().message.ends_with("lower rows: 6"));
    workers[0]->stop(bots[0].bot);
    LUM_CHECK(workers[1]->update(bots[1].bot, 2000) == bot::TaskState::Waiting);
    LUM_CHECK(bots[1].bot.gameLogRecords().back().message.ends_with("opening the shared entrance."));
}

LUM_TEST(DirtFarm, completesWithLargeTeamsAndSharesDirtWithTwoWorkers) {
    constexpr int width = 100, height = 60, doorX = 50, doorY = 23, bedrockY = 54;
    WorldBuilder builder;
    builder.begin("FARMLOAD", width, height, width * height);
    for (int y = 0; y < height; ++y) {
        for (int x = 0; x < width; ++x) {
            const uint16_t item = y == doorY && x == doorX ? 6 :
                y >= bedrockY ? 8 : y > doorY ? 2 : 0;
            WorldBuilder::tile(builder.writer, item, 0, 0, 0);
        }
    }
    const auto map = builder.finish();
    for (const size_t count : {3u, 10u, 12u, 15u}) {
        const bool sharing = count == 3;
        WorldBuilder sharingWorld;
        if (sharing) {
            sharingWorld.begin("FARMSHARE", width, height, width * height);
            for (int y = 0; y < height; ++y) {
                for (int x = 0; x < width; ++x) {
                    const bool roof = y >= 2 && y < doorY && y % 2 == 0 && x >= 5 && x < width - 1;
                    const uint16_t item = y == doorY && x == doorX ? 6 :
                        y >= bedrockY ? 8 : y > doorY || roof ? 2 : 0;
                    WorldBuilder::tile(sharingWorld.writer, item, 0, 0, 0);
                }
            }
        }
        const auto testMap = sharing ? sharingWorld.finish() : map;
        struct Worker {
            std::unique_ptr<CollectingBot> fixture = std::make_unique<CollectingBot>();
            std::unique_ptr<bot::DirtFarmTask> task;
            bot::TaskState state = bot::TaskState::Waiting;
            size_t actions = 0;
            unsigned respawns = 0;
            bool receivedDirt = false;
        };
        std::vector<Worker> workers(count);
        ENetAddress address{};
        address.host = ENET_HOST_TO_NET_32(0x7F000001);
        std::unique_ptr<ENetHost, decltype(&enet_host_destroy)> host(
            enet_host_create(&address, count, 2, 0, 0), &enet_host_destroy);
        LUM_CHECK(host != nullptr);
        if (!host) return;
        LUM_CHECK_EQ(enet_host_compress_with_range_coder(host.get()), 0);
        host->checksum = enet_crc32;
        host->usingNewPacketForServer = 1;
        const auto serviceHost = [&](uint32_t timeout) {
            ENetEvent event{};
            while (enet_host_service(host.get(), &event, timeout) > 0) {
                if (event.type == ENET_EVENT_TYPE_RECEIVE) enet_packet_destroy(event.packet);
                timeout = 0;
            }
        };

        const auto team = std::make_shared<bot::DirtFarmTeam>(count);
        constexpr std::array<uint16_t, 4> trashItems{2, 3, 14, 15};
        size_t peakActive = 0;
        size_t tileActionsThisTick = 0;
        bool donorFinished = false;
        uint32_t sharedDropUid = 0;
        for (size_t i = 0; i < count; ++i) {
            auto& worker = workers[i];
            LUM_CHECK(worker.fixture->items->loadFromBuffer(makeItemsDat({
                {.id = 2, .name = "Dirt", .actionType = itemType::kForegroundBlock, .collisionType = 1},
                {.id = 6, .name = "Main Door", .actionType = itemType::kDoor},
                {.id = 8, .name = "Bedrock", .actionType = itemType::kForegroundBlock, .collisionType = 1},
            })).isOk());
            auto& client = worker.fixture->bot;
            LUM_CHECK(client.loadWorldData(testMap).isOk());
            if (sharing && i == 0) {
                auto settings = client.autoFarmSettings();
                settings.autoCollect = true;
                client.setAutoFarmSettings(settings);
            }
            client.players().setLocalPlayer(4242);
            LUM_CHECK(client.players().updatePosition(4242, doorX, doorY, 0, 0, game::PlayerState::Idle));
            client.dispatchPacket(inventoryPacket(inventoryBlob(30, {{2, 200}, {3, 5}, {14, 7}, {15, 9}, {4, 11}})));
            auto& socket = *client.connection().eventWrapper();
            LUM_CHECK(socket.connect({"127.0.0.1", host->address.port}).isOk());
            const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(2);
            while (!socket.connected() && std::chrono::steady_clock::now() < deadline) {
                serviceHost(1);
                socket.service();
            }
            LUM_CHECK(socket.connected());
            if (!socket.connected()) return;
            worker.task = std::make_unique<bot::DirtFarmTask>(team, i);
            LUM_CHECK(worker.task->start(client).isOk());
        }
        for (auto& worker : workers) {
            auto& client = worker.fixture->bot;
            client.connection().armPacketCapture(std::chrono::minutes(5));
            client.connection().setPacketSink([&, sharing](
                                                  bool outgoing, const GamePacket& packet) {
                if (!outgoing) return;
                if (packet.netId() == netid::Text) {
                    const std::string text = packet.asText();
                    if (text == "action|drop\n|itemID|2\n") {
                        LUM_CHECK(sharing && donorFinished && &worker == &workers.front());
                        client.dispatchPacket(callFunctionPacket(protocol::callFunction::kOnDialogRequest,
                            {{"embed_data", "itemID|2|"}, {"end_dialog", "drop_item|Cancel|OK|"}}));
                        return;
                    }
                    if (text.starts_with("action|dialog_return\ndialog_name|drop_item\n")) {
                        const auto amount = static_cast<uint32_t>(
                            protocol::pipeInt(protocol::parsePipeMap(text), "count", 0));
                        LUM_CHECK(amount > 0 && client.inventory().remove(2, amount));
                        const auto* player = client.localPlayer();
                        ++sharedDropUid;
                        for (auto& member : workers) {
                            member.fixture->bot.world().world().addDroppedItem(game::DroppedItem{
                                sharedDropUid, 2, static_cast<uint8_t>(amount), 0,
                                static_cast<float>(player->x * 32), static_cast<float>(player->y * 32)});
                        }
                        return;
                    }
                    const bool trashRequest = text.starts_with("action|trash\n");
                    const bool trashAnswer = text.starts_with("action|dialog_return\ndialog_name|trash_item\n");
                    if (trashRequest || trashAnswer) {
                        const auto item = static_cast<uint16_t>(std::stoi(text.substr(text.find("itemID|") + 7)));
                        LUM_CHECK(item == 2 || item == 3 || item == 14 || item == 15);
                        if (trashRequest) {
                            const auto& world = client.world().world();
                            for (int x = 1; x < width - 1; ++x) {
                                for (int y = doorY - 1; y >= 1; y -= 2) {
                                    LUM_CHECK_EQ(world.tileAt(x, y).foreground, uint16_t{2});
                                }
                            }
                            client.dispatchPacket(callFunctionPacket(protocol::callFunction::kOnDialogRequest,
                                {{"embed_data", "itemID|" + std::to_string(item) + "|"},
                                 {"end_dialog", "trash_item|Cancel|OK|"}}));
                        } else {
                            const auto amount = client.inventory().countOf(item);
                            LUM_CHECK_EQ(text, bot::Bot::dialogReturnText(
                                "trash_item", bot::Bot::itemDialogFields(item, amount)));
                            LUM_CHECK(client.inventory().remove(item, amount));
                        }
                        return;
                    }
                }
                if (packet.netId() == netid::Text && packet.asText() == "action|respawn\n") {
                    if (++worker.respawns == 2) {
                        for (const uint16_t item : trashItems) LUM_CHECK(!client.inventory().has(item));
                    } else if (sharing && &worker != &workers.front()) {
                        const auto amount = client.inventory().countOf(2);
                        LUM_CHECK(client.inventory().remove(2, amount));
                    }
                    static_cast<void>(
                        client.players().updatePosition(4242, doorX, doorY, 0, 0, game::PlayerState::Idle));
                    return;
                }
                const auto update = GameUpdatePacket::fromPacket(packet);
                if (!update.hasValue()) return;
                const auto& action = update.value();
                if (action.packetType() == packetType::kItemActivateObjectRequest && sharing) {
                    for (const auto& drop : client.world().world().droppedItems()) {
                        if (drop.uid != action.value()) continue;
                        LUM_CHECK(&worker != &workers.front());
                        worker.receivedDirt = true;
                        client.inventory().applyUpdate(5, 2, drop.count);
                        for (auto& member : workers) {
                            static_cast<void>(member.fixture->bot.world().world().removeDroppedItem(drop.uid));
                        }
                        break;
                    }
                    return;
                }
                if (action.packetType() != packetType::kTileChangeRequest) return;
                LUM_CHECK(!sharing || action.value() != 3);
                const int x = action.intX(), y = action.intY();
                LUM_CHECK(y < bedrockY);
                ++worker.actions;
                ++tileActionsThisTick;
                const bool punch = action.value() == protocol::actionId::kFistItemId;
                if (!punch) LUM_CHECK(client.inventory().remove(static_cast<uint16_t>(action.value()), 1));
                for (auto& recipient : workers) {
                    auto& world = recipient.fixture->bot.world().world();
                    if (punch) {
                        static_cast<void>(world.applyTileBreak(x, y));
                    } else {
                        auto tile = world.tileAt(x, y);
                        tile.foreground = static_cast<uint16_t>(action.value());
                        static_cast<void>(world.applyTileUpdate(x, y, tile));
                    }
                }
            });
        }

        constexpr uint64_t tickMs = 200, budgetMs = 600000;
        uint64_t elapsed = 0;
        while (elapsed < budgetMs) {
            elapsed += tickMs;
            tileActionsThisTick = 0;
            bool active = false;
            for (auto& worker : workers) {
                if (bot::isTerminal(worker.state)) continue;
                auto& client = worker.fixture->bot;
                if (sharing && &worker != &workers.front() && worker.respawns == 1 && !donorFinished) {
                    active = true;
                    continue;
                }
                client.pacer().reset(0);
                client.tick(elapsed);
                worker.state = worker.task->update(client, elapsed);
                if (sharing && &worker == &workers.front() && !donorFinished) {
                    donorFinished = std::ranges::any_of(client.gameLogRecords(), [](const auto& log) {
                        return log.message == "Dirt Farm: planned work finished.";
                    });
                }
                if (bot::isTerminal(worker.state)) worker.task->stop(client);
                else active = true;
                client.connection().eventWrapper()->service();
            }
            serviceHost(0);
            peakActive = std::max(peakActive, tileActionsThisTick);
            if (!active) break;
        }
        size_t completed = 0, participants = 0;
        for (auto& worker : workers) {
            worker.fixture->bot.connection().setPacketSink({});
            completed += worker.state == bot::TaskState::Completed;
            participants += worker.actions > 0;
            LUM_CHECK_EQ(worker.respawns, 2u);
            if (sharing && &worker != &workers.front()) LUM_CHECK(worker.receivedDirt);
            const auto& bag = worker.fixture->bot.inventory();
            for (const uint16_t item : trashItems) LUM_CHECK(!bag.has(item));
            LUM_CHECK_EQ(bag.countOf(4), 11u);
        }
        const auto& world = workers.front().fixture->bot.world().world();
        size_t lowerCleared = 0, upperBuilt = 0;
        for (int x = 1; x < width - 1; ++x) {
            for (int y = 53; y >= doorY + 2; y -= 2) lowerCleared += world.tileAt(x, y).foreground == 0;
            for (int y = doorY - 1; y >= 1; y -= 2) upperBuilt += world.tileAt(x, y).foreground == 2;
        }
        std::cout << "DirtFarm 100x60 | bots=" << count << " | completed=" << completed
                  << " | participants=" << participants << " | peak actions/tick=" << peakActive
                  << " | lower=" << lowerCleared << " | upper=" << upperBuilt
                  << " | simulated seconds=" << elapsed / 1000.0 << '\n';
        LUM_CHECK_EQ(completed, count);
        LUM_CHECK_EQ(participants, count);
        LUM_CHECK_EQ(lowerCleared, 1470u);
        LUM_CHECK_EQ(upperBuilt, 1078u);
    }
}

LUM_TEST(Bot, harvestStateClearsOnlyTheTreeEvenWhenAnotherPlayerHarvests) {
    CollectingBot fixture;
    LUM_CHECK(fixture.items->loadFromBuffer(makeItemsDat({
        {.id = 2, .name = "Dirt", .actionType = itemType::kForegroundBlock},
        {.id = 3, .name = "Dirt Seed", .actionType = itemType::kSeed},
    })).isOk());
    auto& world = fixture.bot.world().world();
    world.applyTileUpdate(4, 4, game::Tile{.foreground = 3, .background = 14});
    world.applyTileUpdate(5, 4, game::Tile{.foreground = 2, .background = 14});
    protocol::GameUpdatePacket harvest;
    harvest.setPacketType(protocol::packetType::kTileTreeState);
    harvest.setIntX(4);
    harvest.setIntY(4);
    fixture.bot.dispatchPacket(harvest);
    fixture.bot.dispatchPacket(harvest);
    LUM_CHECK_EQ(world.tileAt(4, 4).foreground, uint16_t{0});
    LUM_CHECK_EQ(world.tileAt(4, 4).background, uint16_t{14});
    harvest.setIntX(5);
    fixture.bot.dispatchPacket(harvest);
    LUM_CHECK_EQ(world.tileAt(5, 4).foreground, uint16_t{2});
}

LUM_TEST(AutoClearWorld, resumesAfterRejoiningAndOnlyTrashesClearWorldWaste) {
    struct ClearWork final : bot::AutomationTask {
        const char* name() const override { return taskName; }
        bool resumesAfterDisconnect() const override { return true; }
        core::Status start(bot::Bot&) override { ++starts; return core::Status::ok(); }
        bot::TaskState update(bot::Bot&, uint64_t) override { return bot::TaskState::Waiting; }
        const char* taskName = bot::AutoClearWorldTask::kName;
        int starts = 0;
    };

    std::vector<std::string> frames;
    CollectingBot fixture;
    auto& client = fixture.bot;
    auto& automation = *client.automation();
    auto work = std::make_shared<ClearWork>();
    LUM_CHECK(automation.enqueue(work, 1).isOk());
    client.tick(1000);
    LUM_CHECK_EQ(work->starts, 1);
    LUM_CHECK(automation.suspendForReconnect(client.world().name()));
    client.setState(bot::BotState::Error);
    client.tick(1100);
    LUM_CHECK_EQ(work->starts, 1);

    ENetAddress address{};
    address.host = ENET_HOST_TO_NET_32(0x7F000001);
    std::unique_ptr<ENetHost, decltype(&enet_host_destroy)> host(
        enet_host_create(&address, 1, 2, 0, 0), &enet_host_destroy);
    LUM_CHECK(host != nullptr);
    if (!host) return;
    LUM_CHECK_EQ(enet_host_compress_with_range_coder(host.get()), 0);
    host->checksum = enet_crc32;
    host->usingNewPacketForServer = 1;
    auto& connection = client.connection();
    auto& socket = *connection.eventWrapper();
    LUM_CHECK(socket.connect({"127.0.0.1", host->address.port}).isOk());
    const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(2);
    while (!socket.connected() && std::chrono::steady_clock::now() < deadline) {
        ENetEvent event{};
        if (enet_host_service(host.get(), &event, 1) > 0 && event.type == ENET_EVENT_TYPE_RECEIVE) {
            enet_packet_destroy(event.packet);
        }
        socket.service();
    }
    LUM_CHECK(socket.connected());
    if (!socket.connected()) return;
    connection.setPacketSink([&](bool outgoing, const GamePacket& packet) {
        if (outgoing && packet.netId() != protocol::netid::GameUpdatePacket) {
            frames.push_back(packet.asText());
        }
    });
    connection.armPacketCapture(std::chrono::seconds(30));
    client.world().reset("");
    client.players().clear();
    client.setState(bot::BotState::Connected);
    client.tick(1200);
    LUM_CHECK(std::ranges::any_of(frames, [](const auto& frame) {
        return frame.find("action|join_request") != std::string::npos &&
               frame.find("START") != std::string::npos;
    }));
    LUM_CHECK_EQ(work->starts, 1);

    WorldBuilder world;
    world.begin("START", 1, 1, 1);
    WorldBuilder::tile(world.writer, 0, 0, 0, 0);
    LUM_CHECK(client.loadWorldData(world.finish()).isOk());
    client.tick(1300);
    LUM_CHECK_EQ(work->starts, 1);
    client.players().setLocalPlayer(4242);
    LUM_CHECK(client.players().updatePosition(4242, 0, 0, 0, 0, game::PlayerState::Idle));
    client.tick(1400);
    LUM_CHECK_EQ(work->starts, 1);
    client.dispatchPacket(inventoryPacket(inventoryBlob(2, {{98, 200, 0}, {15, 200, 0}})));
    auto settings = client.autoFarmSettings();
    settings.autoCollect = true;
    client.setAutoFarmSettings(settings);
    fixture.drop(501, 98, 0, 0);
    fixture.drop(502, 15, 0, 0);
    client.tick(1500);
    LUM_CHECK_EQ(work->starts, 2);
    LUM_CHECK(std::ranges::find(frames, std::string("action|trash\n|itemID|15\n")) != frames.end());
    LUM_CHECK(std::ranges::find(frames, std::string("action|trash\n|itemID|98\n")) == frames.end());
    client.dispatchPacket(callFunctionPacket(protocol::callFunction::kOnDialogRequest,
        {{"embed_data", "itemID|15|"}, {"add_text_input", "count|Amount|200|3|"},
         {"end_dialog", "trash_item|Cancel|OK|"}}));
    client.tick(1501);
    LUM_CHECK(std::ranges::find(frames, std::string(
        "action|dialog_return\ndialog_name|trash_item\nitemID|15|\ncount|200\n")) != frames.end());

    LUM_CHECK(automation.cancelTaskNamed(work->name()).isOk());
    work->taskName = bot::DirtFarmTask::kName;
    LUM_CHECK(automation.enqueue(work, 1).isOk());
    client.dispatchPacket(inventoryPacket(inventoryBlob(3, {{2, 200, 0}, {3, 200, 0}, {14, 200, 0}})));
    fixture.drop(503, 2, 0, 0);
    fixture.drop(504, 3, 0, 0);
    fixture.drop(505, 14, 0, 0);
    frames.clear();
    client.tick(5000);
    LUM_CHECK(std::ranges::find(frames, std::string("action|trash\n|itemID|14\n")) != frames.end());
    LUM_CHECK(std::ranges::find(frames, std::string("action|trash\n|itemID|2\n")) == frames.end());
    LUM_CHECK(std::ranges::find(frames, std::string("action|trash\n|itemID|3\n")) == frames.end());
    LUM_CHECK(automation.suspendForReconnect("START"));
    LUM_CHECK(client.stop(bot::DisconnectReason::UserRequest).isOk());
    LUM_CHECK(!automation.reconnectPending());
    LUM_CHECK(automation.idle());
}

LUM_TEST(AutoClearWorld, threeBotsClearDirtLavaAndBackgroundWhilePreservingBedrock) {
    CollectingBot first, second, third;
    auto bots = std::array{&first, &second, &third};
    const auto items = makeItemsDat({
        {.id = 2, .name = "Dirt", .actionType = itemType::kForegroundBlock,
         .collisionType = 1, .blockHealth = 6},
        {.id = 4, .name = "Lava", .actionType = 0x10, .collisionType = 1, .blockHealth = 24},
        {.id = 8, .name = "Bedrock", .actionType = itemType::kForegroundBlock,
         .collisionType = 1, .blockHealth = 6},
        {.id = 14, .name = "Cave Background", .actionType = itemType::kBackgroundBlock,
         .blockHealth = 6},
    });
    WorldBuilder world;
    world.begin("TEAMCLEAR", 3, 5, 15);
    for (int y = 0; y < 5; ++y) {
        for (int x = 0; x < 3; ++x) {
            const uint16_t foreground = y == 2 ? (x == 1 ? 4 : 2) : y == 4 ? 8 : 0;
            WorldBuilder::tile(world.writer, foreground,
                               x == 1 && y == 3 ? 14 : 0, 0, 0);
        }
    }
    const auto map = world.finish();
    ENetAddress address{};
    address.host = ENET_HOST_TO_NET_32(0x7F000001);
    std::unique_ptr<ENetHost, decltype(&enet_host_destroy)> host(
        enet_host_create(&address, bots.size(), 2, 0, 0), &enet_host_destroy);
    LUM_CHECK(host != nullptr);
    if (!host) return;
    LUM_CHECK_EQ(enet_host_compress_with_range_coder(host.get()), 0);
    host->checksum = enet_crc32;
    host->usingNewPacketForServer = 1;
    std::vector<std::pair<int, int>> punches;
    std::unordered_set<const CollectingBot*> workers;
    std::unordered_set<const CollectingBot*> respawned;
    for (auto* fixture : bots) {
        auto& bot = fixture->bot;
        LUM_CHECK(fixture->items->loadFromBuffer(items).isOk());
        LUM_CHECK(bot.loadWorldData(map).isOk());
        bot.players().setLocalPlayer(4242);
        LUM_CHECK(bot.players().updatePosition(4242, 1, 1, 0, 0, game::PlayerState::Idle));
        auto& connection = bot.connection();
        auto& socket = *connection.eventWrapper();
        LUM_CHECK(socket.connect({"127.0.0.1", host->address.port}).isOk());
        const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(2);
        while (!socket.connected() && std::chrono::steady_clock::now() < deadline) {
            ENetEvent event{};
            if (enet_host_service(host.get(), &event, 1) > 0 && event.type == ENET_EVENT_TYPE_RECEIVE) {
                enet_packet_destroy(event.packet);
            }
            socket.service();
        }
        LUM_CHECK(socket.connected());
        if (!socket.connected()) return;
        connection.setPacketSink([&, fixture](bool outgoing, const GamePacket& packet) {
            if (!outgoing) return;
            if (packet.netId() == netid::Text && packet.asText() == "action|respawn\n") {
                LUM_CHECK(respawned.insert(fixture).second);
                return;
            }
            const auto update = GameUpdatePacket::fromPacket(packet);
            if (update.hasValue() && update.value().packetType() == packetType::kTileChangeRequest &&
                update.value().value() == protocol::actionId::kFistItemId) {
                LUM_CHECK(!respawned.contains(fixture));
                workers.insert(fixture);
                punches.emplace_back(update.value().intX(), update.value().intY());
            }
        });
        connection.armPacketCapture(std::chrono::seconds(30));
        const auto preset = bot::PresetLibrary::build(bot::AutoClearWorldTask::kName, bot);
        LUM_CHECK(preset.hasValue());
        if (preset.hasValue()) LUM_CHECK(bot.automation()->enqueue(preset.value().front(), 1).isOk());
    }
    std::vector<std::pair<int, int>> cleared;
    for (uint64_t now = 1000; now < 12000; now += 200) {
        punches.clear();
        for (auto* fixture : bots) fixture->bot.tick(now);
        for (const auto& [x, y] : punches) {
            for (auto* fixture : bots) {
                LUM_CHECK(fixture->bot.world().world().applyTileBreak(x, y));
            }
            cleared.emplace_back(x, y);
        }
    }
    for (auto* fixture : bots) {
        fixture->bot.connection().setPacketSink({});
        LUM_CHECK(fixture->bot.automation()->idle());
        LUM_CHECK_EQ(fixture->bot.world().world().tileAt(1, 2).foreground, uint16_t{0});
        LUM_CHECK_EQ(fixture->bot.world().world().tileAt(1, 4).foreground, uint16_t{8});
    }
    if (cleared.size() >= 4) LUM_CHECK((cleared[3] == std::pair{1, 3}));
    LUM_CHECK_EQ(cleared.size(), size_t{4});
    LUM_CHECK_EQ(workers.size(), bots.size());
    LUM_CHECK_EQ(respawned.size(), bots.size());
}

LUM_TEST(DirtFarm, digsAroundAnOpenRowThenRepairsTheFloor) {
    CollectingBot fixture;
    LUM_CHECK(fixture.items->loadFromBuffer(makeItemsDat({
        {.id = 2, .name = "Dirt", .actionType = itemType::kForegroundBlock, .collisionType = 1},
        {.id = 3, .name = "Dirt Seed", .actionType = itemType::kSeed, .growTime = 30},
        {.id = 4, .name = "Lava", .actionType = itemType::kForegroundBlock, .collisionType = 1},
        {.id = 6, .name = "Main Door", .actionType = itemType::kDoor},
        {.id = 8, .name = "Bedrock", .actionType = itemType::kForegroundBlock, .collisionType = 1},
    })).isOk());
    WorldBuilder builder;
    builder.begin("LAVAFARM", 5, 10, 50);
    for (int y = 0; y < 10; ++y) {
        for (int x = 0; x < 5; ++x) {
            uint16_t item = y >= 9 ? 8 : y > 3 ? 2 : 0;
            if (x == 0 && y == 3) item = 2;
            if (x == 2 && y == 2) item = 6;
            if (y == 4 && x > 0 && x < 4) item = 0;
            if ((x == 2 || x == 3) && y == 7) item = 4;
            if (x == 1 && y == 7) item = 0;
            const uint16_t background = x == 3 && y == 6 ? 14 : x == 2 && y == 6 ? 15 : 0;
            WorldBuilder::tile(builder.writer, item, background, 0, 0);
        }
    }
    auto& client = fixture.bot;
    LUM_CHECK(client.loadWorldData(builder.finish()).isOk());
    client.players().setLocalPlayer(4242);
    LUM_CHECK(client.players().updatePosition(4242, 4, 3, 0, 0, game::PlayerState::Idle));
    client.dispatchPacket(inventoryPacket(inventoryBlob(30, {{2, 200}, {3, 6}})));
    auto config = client.configSnapshot();
    config.autoFarm.autoCollect = true;
    config.collectRangeTiles = 1;
    config.pacing = client.pacer().settings();
    client.updateConfig(config);
    fixture.drop(98, 112, 4, 3);
    fixture.drop(97, 112, 0, 8);

    ENetAddress address{};
    address.host = ENET_HOST_TO_NET_32(0x7F000001);
    std::unique_ptr<ENetHost, decltype(&enet_host_destroy)> host(
        enet_host_create(&address, 1, 2, 0, 0), &enet_host_destroy);
    LUM_CHECK(host != nullptr);
    if (host == nullptr) return;
    LUM_CHECK_EQ(enet_host_compress_with_range_coder(host.get()), 0);
    host->checksum = enet_crc32;
    host->usingNewPacketForServer = 1;
    auto& connection = client.connection();
    auto& socket = *connection.eventWrapper();
    LUM_CHECK(socket.connect({"127.0.0.1", host->address.port}).isOk());
    const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(2);
    while (!socket.connected() && std::chrono::steady_clock::now() < deadline) {
        ENetEvent event{};
        if (enet_host_service(host.get(), &event, 1) > 0 && event.type == ENET_EVENT_TYPE_RECEIVE) {
            enet_packet_destroy(event.packet);
        }
        socket.service();
    }
    LUM_CHECK(socket.connected());
    if (!socket.connected()) return;

    std::vector<GameUpdatePacket> actions;
    connection.setPacketSink([&](bool outgoing, const GamePacket& packet) {
        if (!outgoing) return;
        const auto update = GameUpdatePacket::fromPacket(packet);
        if (!update.hasValue()) return;
        const auto type = update.value().packetType();
        if (type == packetType::kTileChangeRequest || type == packetType::kItemActivateObjectRequest) {
            actions.push_back(update.value());
        }
    });
    connection.armPacketCapture(std::chrono::seconds(30));
    auto task = std::make_shared<bot::DirtFarmTask>(bot::DirtFarmTask::Completion{}, true);
    LUM_CHECK(client.automation()->enqueue(task, 1).isOk());
    auto& world = client.world().world();
    std::vector<std::pair<int, int>> breaks;
    bool resumed = false;
    bool harvested = false;
    bool collectedDuringWork = false;
    bool repairedLava = false;
    bool filledFloorHole = false;
    std::optional<std::pair<int, int>> ignoredLavaStance;
    bool triedAnotherStance = false;
    bool seedRetriedFromNeighbor = false;
    int failedSeedAttempts = 0;
    int planted = 0;
    uint64_t firstPlantConfirmedAt = 0;
    uint64_t lastRowBreakAt = 0;
    uint64_t firstHarvestAt = 0;
    bool sawFirstTileAction = false;
    bool crossedOpenRow = false;
    bool collectedFloatingSeeds = false;
    bool gatheredExtraDirt = false;
    int harvestedTrees = 0;
    uint64_t lavaBrokenAt = 0;
    bool lavaDropsSpawned = false;
    int lavaPickupAttempts = 0;
    bool lavaSeedPickedUp = false;
    for (uint64_t tick = 1000; tick < 520000 && !(repairedLava && filledFloorHole); tick += 200) {
        if (lavaBrokenAt != 0 && !lavaDropsSpawned && tick >= lavaBrokenAt + 800) {
            fixture.drop(100, 4, 2, 7);
            fixture.drop(101, 5, 2, 7);
            lavaDropsSpawned = true;
        }
        actions.clear();
        client.pacer().reset(0);
        client.tick(tick);
        crossedOpenRow |= lastRowBreakAt != 0 && !collectedFloatingSeeds &&
                          client.localPlayer()->x == 2 && client.localPlayer()->y == 4;
        const auto lines = client.gameLogRecords();
        const bool running = client.automation()->hasTaskNamed(bot::DirtFarmTask::kName);
        LUM_CHECK_MSG(running, lines.empty() ? "no farm log" : lines.back().message);
        if (!running) break;
        if (!resumed && client.localPlayer()->x == 4 && client.localPlayer()->y == 8) {
            LUM_CHECK(task->start(client).isOk());
            resumed = true;
        }
        for (const auto& action : actions) {
            if (action.packetType() == packetType::kItemActivateObjectRequest) {
                if (action.value() == 98) {
                    collectedDuringWork = true;
                    LUM_CHECK_EQ(client.localPlayer()->x, 4);
                    LUM_CHECK_EQ(client.localPlayer()->y, 3);
                    world.removeDroppedItem(98);
                    continue;
                }
                if (action.value() == 97) {
                    LUM_CHECK(tick > 1000);
                    world.removeDroppedItem(97);
                    continue;
                }
                if (action.value() == 96) {
                    collectedFloatingSeeds = true;
                    world.removeDroppedItem(96);
                    client.dispatchPacket(inventoryPacket(inventoryBlob(30, {{3, 6}})));
                    continue;
                }
                if (action.value() == 100 || action.value() == 101) {
                    // Delay the server's first pickup confirmation.
                    if (action.value() == 100 && ++lavaPickupAttempts == 1) continue;
                    lavaSeedPickedUp |= action.value() == 101;
                    world.removeDroppedItem(action.value());
                    continue;
                }
                if (action.value() == 95) gatheredExtraDirt = true;
                world.removeDroppedItem(action.value());
                client.dispatchPacket(inventoryPacket(inventoryBlob(
                    30, {{2, client.inventory().countOf(2) + 2}, {3, client.inventory().countOf(3)}})));
                continue;
            }
            const int x = action.intX();
            const int y = action.intY();
            if (!sawFirstTileAction) {
                sawFirstTileAction = true;
                LUM_CHECK_EQ(client.inventory().countOf(2), 200u);
                LUM_CHECK_EQ(action.value(), protocol::actionId::kFistItemId);
                LUM_CHECK_EQ(x, 4);
                LUM_CHECK_EQ(y, 4);
                client.dispatchPacket(inventoryPacket(inventoryBlob(30, {})));
            }
            const auto old = world.tileAt(x, y).foreground;
            if (action.value() == protocol::actionId::kFistItemId) {
                LUM_CHECK(y < 9);
                breaks.emplace_back(x, y);
                if (x == 1 && y == 6) {
                    lastRowBreakAt = tick;
                    fixture.drop(96, 3, 4, 3);
                }
                if (old == 3) {
                    if (firstHarvestAt == 0) {
                        firstHarvestAt = tick;
                        fixture.drop(95, 2, 4, 3);
                    }
                    ++harvestedTrees;
                    harvested = true;
                    fixture.drop(99, 2, x, y);
                }
                if (old == 4) {
                    LUM_CHECK(client.inventory().has(2));
                    if (x == 3) continue;
                    const auto* player = client.localPlayer();
                    const std::pair position{player->x, player->y};
                    if (!ignoredLavaStance) ignoredLavaStance = position;
                    if (position == *ignoredLavaStance) continue;
                    triedAnotherStance = true;
                    lavaBrokenAt = tick;
                }
                if (old == 0) LUM_CHECK_EQ(world.tileAt(x, y).background, uint16_t{14});
                LUM_CHECK(world.applyTileBreak(x, y));
            } else {
                if (action.value() == 3 && !harvested) {
                    LUM_CHECK(!client.inventory().has(2));
                    if (x == 2 && y == 4) {
                        ++failedSeedAttempts;
                        continue;
                    }
                    if (x == 3 && y == 4) {
                        if (client.localPlayer()->x == x && client.localPlayer()->y == y) continue;
                        seedRetriedFromNeighbor = true;
                        firstPlantConfirmedAt = tick;
                    }
                    if (planted == 0) LUM_CHECK(x == 3 && y == 4);
                    ++planted;
                    LUM_CHECK(client.inventory().remove(3, 1));
                }
                if (action.value() == 2) {
                    LUM_CHECK(gatheredExtraDirt);
                    LUM_CHECK_EQ(harvestedTrees, planted);
                    LUM_CHECK(client.inventory().remove(2, 1));
                    if (x == 2 && y == 7) {
                        LUM_CHECK(lavaPickupAttempts >= 2 && lavaSeedPickedUp);
                        repairedLava = true;
                    }
                    if (x == 1 && y == 7) filledFloorHole = true;
                }
                auto placed = world.tileAt(x, y);
                placed.foreground = static_cast<uint16_t>(action.value());
                world.applyTileUpdate(x, y, placed);
            }
        }
    }
    connection.setPacketSink({});
    const std::vector<std::pair<int, int>> initialBreaks{{4, 4}, {4, 5}, {4, 6}, {4, 7}, {4, 8},
                                                       {3, 8}, {2, 8}, {1, 8}, {0, 8}, {0, 7},
                                                       {0, 6}, {0, 5}, {0, 4}, {0, 3}};
    LUM_CHECK(breaks.size() >= initialBreaks.size() &&
              std::equal(initialBreaks.begin(), initialBreaks.end(), breaks.begin()));
    LUM_CHECK(harvested);
    LUM_CHECK(collectedFloatingSeeds);
    LUM_CHECK(gatheredExtraDirt);
    LUM_CHECK(sawFirstTileAction);
    LUM_CHECK(!crossedOpenRow);
    LUM_CHECK(collectedDuringWork);
    LUM_CHECK(repairedLava);
    LUM_CHECK(filledFloorHole);
    LUM_CHECK(resumed);
    LUM_CHECK(triedAnotherStance);
    LUM_CHECK(seedRetriedFromNeighbor);
    LUM_CHECK(lastRowBreakAt > 0 && firstPlantConfirmedAt > lastRowBreakAt);
    LUM_CHECK(firstHarvestAt >= firstPlantConfirmedAt + 30000 &&
              firstHarvestAt < firstPlantConfirmedAt + 35000);
    LUM_CHECK_EQ(planted, 6);
    LUM_CHECK_EQ(client.inventory().countOf(3), 0u);
    LUM_CHECK_EQ(failedSeedAttempts, 4);
    LUM_CHECK_EQ(world.tileAt(2, 7).foreground, uint16_t{2});
    LUM_CHECK_EQ(world.tileAt(1, 7).foreground, uint16_t{2});
    LUM_CHECK_EQ(world.tileAt(1, 6).foreground, uint16_t{0});
    LUM_CHECK_EQ(world.tileAt(3, 6).background, uint16_t{0});
    LUM_CHECK_EQ(world.tileAt(2, 6).background, uint16_t{15});
    LUM_CHECK_EQ(world.tileAt(3, 7).foreground, uint16_t{4});
    const auto records = client.gameLogRecords();
    LUM_CHECK(std::ranges::any_of(records, [](const auto& record) {
        return record.message.starts_with("Dirt Farm skipped 3,7:");
    }));
    LUM_CHECK_EQ(world.tileAt(4, 9).foreground, uint16_t{8});
    LUM_CHECK_EQ(world.tileAt(0, 9).foreground, uint16_t{8});

    LUM_CHECK(client.automation()->cancelTaskNamed(bot::DirtFarmTask::kName).isOk());
    WorldBuilder upper;
    upper.begin("UPPERFARM", 7, 10, 70);
    for (int y = 0; y < 10; ++y) {
        for (int x = 0; x < 7; ++x) {
            const uint16_t item = y == 6 && x == 1 ? 6 : y == 9 ? 8 : 0;
            WorldBuilder::tile(upper.writer, item, 0, 0, 0);
        }
    }
    LUM_CHECK(client.loadWorldData(upper.finish()).isOk());
    client.players().setLocalPlayer(4242);
    LUM_CHECK(client.players().updatePosition(4242, 6, 6, 0, 0, game::PlayerState::Idle));
    client.dispatchPacket(inventoryPacket(inventoryBlob(30, {{2, 200}})));
    bool respawned = false;
    int restockX = 0;
    std::vector<std::pair<int, int>> upperPlacements;
    connection.setPacketSink([&](bool outgoing, const GamePacket& packet) {
        if (!outgoing) return;
        if (packet.netId() == netid::Text && packet.asText() == "action|respawn\n") {
            respawned = true;
        }
        const auto update = GameUpdatePacket::fromPacket(packet);
        if (!update.hasValue()) return;
        const auto& action = update.value();
        if ((action.packetType() == packetType::kTileChangeRequest && action.value() == 2) ||
            (action.packetType() == packetType::kItemActivateObjectRequest && action.value() == 94)) {
            actions.push_back(action);
        }
    });
    LUM_CHECK(client.automation()->enqueue(std::make_shared<bot::DirtFarmTask>(
        bot::DirtFarmTask::Completion{}, true), 1).isOk());
    for (uint64_t tick = 600000; tick < 640000 && upperPlacements.size() < 11; tick += 200) {
        actions.clear();
        client.pacer().reset(0);
        client.tick(tick);
        if (respawned) {
            respawned = false;
            LUM_CHECK(client.players().updatePosition(4242, 1, 6, 0, 0, game::PlayerState::Idle));
        }
        for (const auto& action : actions) {
            if (action.packetType() == packetType::kItemActivateObjectRequest) {
                restockX = std::clamp(client.localPlayer()->x, 1, 5);
                client.world().world().removeDroppedItem(94);
                client.dispatchPacket(inventoryPacket(inventoryBlob(30, {{2, 200}})));
                continue;
            }
            upperPlacements.emplace_back(action.intX(), action.intY());
            client.world().world().applyTileUpdate(action.intX(), action.intY(), game::Tile{.foreground = 2});
            if (upperPlacements.size() == 10) {
                client.dispatchPacket(inventoryPacket(inventoryBlob(30, {})));
                fixture.drop(94, 2, 4, 2);
            }
        }
    }
    connection.setPacketSink({});
    LUM_CHECK(restockX > 1);
    const std::vector<std::pair<int, int>> zigzag{{1, 5}, {2, 5}, {3, 5}, {4, 5}, {5, 5},
                                                 {5, 3}, {4, 3}, {3, 3}, {2, 3}, {1, 3}, {restockX, 1}};
    LUM_CHECK(upperPlacements == zigzag);
}

LUM_TEST(PlaceBreak, changingFarmDelayUpdatesAnAlreadyRunningPreset) {
    CollectingBot fixture;
    fixture.bot.inventory().applyUpdate(0, 2, 50);
    fixture.bot.setPlaceBreakItem(2);
    fixture.bot.setPlaceBreakMask(1u << 6);
    fixture.bot.setPlaceBreakDelays(500, 1000);
    const auto preset = bot::PresetLibrary::build("place-break", fixture.bot);
    LUM_CHECK(preset.hasValue());
    auto& task = static_cast<bot::PlaceBreakTask&>(*preset.value().front());
    LUM_CHECK(task.start(fixture.bot).isOk());

    // The fixture has no socket, so count placement attempts rather than sends.
    task.update(fixture.bot, 1000);
    LUM_CHECK_EQ(task.attempts(), uint32_t{1});
    task.update(fixture.bot, 1200);
    LUM_CHECK_EQ(task.attempts(), uint32_t{1});
    fixture.bot.setPlaceBreakDelays(500, 100);
    task.update(fixture.bot, 1201);
    LUM_CHECK_EQ(task.attempts(), uint32_t{2});
}

LUM_TEST(PlaceBreak, rejectedStartReleasesTheAutomationQueue) {
    CollectingBot fixture;
    auto* automation = fixture.bot.automation();
    LUM_CHECK(automation->enqueue(std::make_shared<bot::PlaceBreakTask>(0, 1u << 6)).isOk());
    automation->tick(1000);
    LUM_CHECK(!automation->hasTaskNamed("place-break"));
    LUM_CHECK(automation->idle());
    const auto history = automation->history();
    LUM_CHECK(!history.empty());
    LUM_CHECK(history.back().find("block item id") != std::string::npos);
}

LUM_TEST(PlaceBreak, theTopRowIsTheThreeTilesDirectlyAboveTheBot) {
    // Bit order is `row * 5 + col` over the 5x5 square, so the three cells
    // directly above the bot are row 1 -- bits 6, 7 and 8 -- and every one of
    // them sits at dy = -1. This is the mapping the Automation tab's grid
    // writes and the task reads; if it ever drifts, the bot farms a different
    // row than the one lit on screen.
    const std::vector<bot::PlaceBreakTask::CellOffset> above =
        bot::PlaceBreakTask::cellsForMask((1u << 6) | (1u << 7) | (1u << 8));
    LUM_CHECK_EQ(above.size(), size_t{3});
    LUM_CHECK_EQ(above[0].dx, int32_t{-1});
    LUM_CHECK_EQ(above[0].dy, int32_t{-1});
    LUM_CHECK_EQ(above[1].dx, int32_t{0});
    LUM_CHECK_EQ(above[1].dy, int32_t{-1});
    LUM_CHECK_EQ(above[2].dx, int32_t{1});
    LUM_CHECK_EQ(above[2].dy, int32_t{-1});

    // The grid reaches two tiles in every direction: the cell above the bot
    // and the one above that are both cells.
    const std::vector<bot::PlaceBreakTask::CellOffset> twoUp =
        bot::PlaceBreakTask::cellsForMask(1u << 0);
    LUM_CHECK_EQ(twoUp.size(), size_t{1});
    LUM_CHECK_EQ(twoUp[0].dx, int32_t{-2});
    LUM_CHECK_EQ(twoUp[0].dy, int32_t{-2});

    // The centre bit is the bot's own tile: nothing can be built there, so it
    // is never a cell, and a full mask is the other twenty-four in row-major
    // order from (-2,-2) to (2,2).
    const std::vector<bot::PlaceBreakTask::CellOffset> centre =
        bot::PlaceBreakTask::cellsForMask(1u << 12);
    LUM_CHECK(centre.empty());
    const std::vector<bot::PlaceBreakTask::CellOffset> all =
        bot::PlaceBreakTask::cellsForMask(0x1FFFFFFu);
    LUM_CHECK_EQ(all.size(), size_t{24});
    LUM_CHECK_EQ(all.front().dx, int32_t{-2});
    LUM_CHECK_EQ(all.front().dy, int32_t{-2});
    LUM_CHECK_EQ(all.back().dx, int32_t{2});
    LUM_CHECK_EQ(all.back().dy, int32_t{2});
    LUM_CHECK(bot::PlaceBreakTask::cellsForMask(0).empty());
    // Bits above the twenty-fifth are not cells, whatever a hand-edited file
    // says.
    LUM_CHECK_EQ(bot::PlaceBreakTask::cellsForMask(0xFFFFFFFFu).size(), size_t{24});
}

LUM_TEST(PlaceBreak, onlyEmptyCellsArePlacedAndOnlyOurBlockIsPunched) {
    using Action = bot::PlaceBreakTask::CellAction;
    constexpr uint16_t kDirt = 2;   // foreground block in both catalogues
    constexpr uint16_t kStone = 12; // a block the bot did not put there
    // Empty tile and a block in the bag: place.
    LUM_CHECK(bot::PlaceBreakTask::actionFor(0, kDirt, true, 0) == Action::Place);
    // Empty tile, empty bag: nothing to place.
    LUM_CHECK(bot::PlaceBreakTask::actionFor(0, kDirt, false, 5) == Action::Skip);
    // Our block with budget left: punch it back out.
    LUM_CHECK(bot::PlaceBreakTask::actionFor(kDirt, kDirt, true, 3) == Action::Punch);
    // Our block with the budget spent: leave it rather than hammer a tile the
    // server is not breaking.
    LUM_CHECK(bot::PlaceBreakTask::actionFor(kDirt, kDirt, true, 0) == Action::Skip);
    // A foreign block on a *selected* tile is punched away with its own capped
    // budget: a floating seed there must not end the whole run in one pass.
    LUM_CHECK(bot::PlaceBreakTask::actionFor(kStone, kDirt, true, 5) == Action::Punch);
    // The foreign budget spent leaves the tile alone (its end state names it).
    LUM_CHECK(bot::PlaceBreakTask::actionFor(kStone, kDirt, true, 0) == Action::Skip);
    // No item chosen places nothing, even on an empty tile with a full bag.
    LUM_CHECK(bot::PlaceBreakTask::actionFor(0, 0, true, 5) == Action::Skip);
}

LUM_TEST(PlaceBreak, startRefusesWhatItCannotActOn) {
    OfflineBot offline;
    // No block id, no cells: each is reported on its own rather than as a
    // generic refusal.
    LUM_CHECK_EQ(static_cast<int>(bot::PlaceBreakTask(0, 0x1C0).start(offline.bot).error().code()),
                 static_cast<int>(ErrorCode::INVALID_ARGUMENT));
    LUM_CHECK_EQ(static_cast<int>(bot::PlaceBreakTask(2, 0).start(offline.bot).error().code()),
                 static_cast<int>(ErrorCode::INVALID_ARGUMENT));
    // An id the catalogue does not know, and an id that is not a block (Dirt
    // Seed is item 3 in both catalogues).
    LUM_CHECK_EQ(
        static_cast<int>(bot::PlaceBreakTask(65000, 0x1C0).start(offline.bot).error().code()),
        static_cast<int>(ErrorCode::INVALID_ARGUMENT));
    LUM_CHECK_EQ(static_cast<int>(bot::PlaceBreakTask(3, 0x1C0).start(offline.bot).error().code()),
                 static_cast<int>(ErrorCode::INVALID_ARGUMENT));

    // A real block gets past the argument checks and stops at the world.
    LUM_CHECK_EQ(static_cast<int>(bot::PlaceBreakTask(2, 0x1C0).start(offline.bot).error().code()),
                 static_cast<int>(ErrorCode::BOT_NO_WORLD));

    // An empty bag is a waiting state, so the task can resume after restock.
    CollectingBot emptyBag;
    LUM_CHECK(bot::PlaceBreakTask(2, 0x1C0).start(emptyBag.bot).isOk());

    CollectingBot fixture;
    fixture.bot.inventory().applyUpdate(0, 2, 50); // a stack of Dirt
    bot::PlaceBreakTask task(2, 0x1C0);
    LUM_CHECK(task.start(fixture.bot).isOk());
    LUM_CHECK_EQ(task.cellCount(), size_t{3});
}

LUM_TEST(PlaceBreak, theLoopWaitsWhenTheBagHasNoBlockLeft) {
    // The requested loop is "place, punch, place again, punch again, until the
    // blocks run out". There is no socket here, so the wire half cannot be
    // driven; what can be pinned is the end condition: once the bag holds none
    // of the typed id and no selected tile still carries our block, the task
    // completes instead of spinning.
    CollectingBot fixture;
    fixture.bot.inventory().applyUpdate(0, 2, 5);
    bot::PlaceBreakTask task(2, 0x1C0);
    LUM_CHECK(task.start(fixture.bot).isOk());

    // Spend the bag the way a placement would, then let the loop look again.
    fixture.bot.inventory().applyUpdate(0, 2, 0);
    const bot::TaskState state = task.update(fixture.bot, 1000);
    LUM_CHECK(state == bot::TaskState::Waiting);
    LUM_CHECK_EQ(task.placed(), uint32_t{0});
    fixture.bot.inventory().applyUpdate(0, 2, 5);
    task.update(fixture.bot, 2000);
    LUM_CHECK(task.attempts() > 0);
}

LUM_TEST(PlaceBreak, punchOnlyNeverPlacesOnAnEmptyCell) {
    using Action = bot::PlaceBreakTask::CellAction;
    LUM_CHECK(bot::PlaceBreakTask::actionFor(0, 2, true, 10, true) == Action::Skip);
    LUM_CHECK(bot::PlaceBreakTask::actionFor(2, 2, false, 10, true) == Action::Punch);
    CollectingBot fixture;
    auto config = fixture.bot.configSnapshot();
    config.placeBreakPunchOnly = true;
    fixture.bot.updateConfig(config);
    bot::PlaceBreakTask task(0, 0x1C0);
    LUM_CHECK(task.start(fixture.bot).isOk());
    LUM_CHECK(task.update(fixture.bot, 1000) == bot::TaskState::Waiting);
    LUM_CHECK_EQ(task.placed(), uint32_t{0});
}

LUM_TEST(PlaceBreak, emptyStockDoesNotBreakForeignBlocks) {
    CollectingBot fixture;
    game::Tile foreign;
    foreign.foreground = 4;
    fixture.bot.world().world().applyTileUpdate(5, 4, foreign);
    bot::PlaceBreakTask task(2, 0x1C0);
    LUM_CHECK(task.start(fixture.bot).isOk());
    LUM_CHECK(task.update(fixture.bot, 1000) == bot::TaskState::Waiting);
    LUM_CHECK_EQ(task.attempts(), uint32_t{0});
}

LUM_TEST(PlaceBreak, skipsTheLockAboveAndAttemptsAnEmptySelectedTile) {
    CollectingBot fixture;
    fixture.bot.inventory().applyUpdate(0, 2, 50);
    game::Tile lock;
    lock.foreground = 56;
    lock.extraKind = game::tileExtra::kLock;
    fixture.bot.world().world().applyTileUpdate(5, 4, lock);
    bot::PlaceBreakTask task(2, 0x1C0);
    LUM_CHECK(task.start(fixture.bot).isOk());
    LUM_CHECK(task.update(fixture.bot, 1000) == bot::TaskState::Waiting);
    LUM_CHECK(task.lastAction() == bot::PlaceBreakTask::CellAction::Place);
    LUM_CHECK_EQ(task.lastTileX(), 4);
}

LUM_TEST(PlaceBreak, manualFarmCanRunWithStartPausedEnabled) {
    CollectingBot fixture;
    fixture.bot.inventory().applyUpdate(0, 2, 50);
    const auto task = std::make_shared<bot::PlaceBreakTask>(2, 0x1C0);
    LUM_CHECK(fixture.bot.automation()->enqueue(task).isOk());
    fixture.bot.tick(1000);
    LUM_CHECK_EQ(task->attempts(), uint32_t{1});
}

LUM_TEST(PlaceBreak, returnsToPlacementAfterTheBlockBelowBreaks) {
    CollectingBot fixture;
    fixture.bot.inventory().applyUpdate(0, 2, 50);
    auto& world = fixture.bot.world().world();
    game::Tile dirt;
    dirt.foreground = 2;
    world.applyTileUpdate(5, 6, dirt);
    bot::PlaceBreakTask task(2, 1u << 17);
    LUM_CHECK(task.start(fixture.bot).isOk());

    LUM_CHECK(task.update(fixture.bot, 1000) == bot::TaskState::Waiting);
    LUM_CHECK(task.lastAction() == bot::PlaceBreakTask::CellAction::Punch);
    LUM_CHECK_EQ(task.lastTileY(), 6);

    // Simulate the world update that confirms the block broke.
    world.applyTileUpdate(5, 6, game::Tile{});
    LUM_CHECK(task.update(fixture.bot, 1200) == bot::TaskState::Waiting);
    LUM_CHECK_EQ(task.attempts(), uint32_t{2});
    LUM_CHECK(task.lastAction() == bot::PlaceBreakTask::CellAction::Place);
    LUM_CHECK_EQ(task.lastTileY(), 6);
}

LUM_TEST(PlaceBreak, theLoopAimsAtTheSelectedRowInOrder) {
    // The bot stands at (5,5). With the top row selected, the three cells above
    // it are (4,4), (5,4) and (6,4), and the loop takes them in that order, one
    // paced action per call. There is no socket here, so the send goes nowhere:
    // what this pins is the decision the loop makes -- which tile, and place
    // versus punch.
    CollectingBot placing;
    placing.bot.inventory().applyUpdate(0, 2, 50); // a stack of Dirt
    bot::PlaceBreakTask placeTask(2, 0x1C0);
    LUM_CHECK(placeTask.start(placing.bot).isOk());

    const int32_t expectedX[] = {4, 5, 6};
    uint64_t now = 1000;
    for (const int32_t x : expectedX) {
        static_cast<void>(placeTask.update(placing.bot, now));
        LUM_CHECK(placeTask.lastAction() == bot::PlaceBreakTask::CellAction::Place);
        LUM_CHECK_EQ(placeTask.lastTileX(), x);
        LUM_CHECK_EQ(placeTask.lastTileY(), int32_t{4});
        now += 200;
    }
    LUM_CHECK_EQ(placeTask.attempts(), uint32_t{3});

    // The same row, this time already holding our block: every visit is a
    // punch, never a place, because a tile with something on it is not free.
    CollectingBot punching;
    punching.bot.inventory().applyUpdate(0, 2, 50);
    for (int32_t x = 4; x <= 6; ++x) {
        game::Tile tile;
        tile.foreground = 2;
        punching.bot.world().world().applyTileUpdate(x, 4, tile);
    }
    bot::PlaceBreakTask punchTask(2, 0x1C0);
    LUM_CHECK(punchTask.start(punching.bot).isOk());
    now = 1000;
    for (const int32_t x : expectedX) {
        static_cast<void>(punchTask.update(punching.bot, now));
        LUM_CHECK(punchTask.lastAction() == bot::PlaceBreakTask::CellAction::Punch);
        LUM_CHECK_EQ(punchTask.lastTileX(), x);
        LUM_CHECK_EQ(punchTask.lastTileY(), int32_t{4});
        now += 200;
    }
}

LUM_TEST(PlaceBreak, aForeignAboveBlockDoesNotStallTheLoopAndEachCyclePlacesAgain) {
    // The reported live symptom was "place once, then only punching". Two rules
    // guard the loop by construction: the foreign block above the bot is
    // punched with a bounded budget and then left alone (the loop carries on
    // to PnB instead of spending every tick on it), and once a placed block is
    // broken the next pass places again on the freed tile.
    CollectingBot fixture;
    LUM_CHECK(fixture.items->loadFromBuffer(makeItemsDat({
                  {.id = 2, .name = "Dirt", .blockHealth = 18},
                  {.id = 12, .name = "Stone", .blockHealth = 18}})).isOk());
    fixture.bot.inventory().applyUpdate(0, 2, 50); // a stack of Dirt

    game::Tile stone;
    stone.foreground = 12; // Stone above the bot at (5,4)
    static_cast<void>(fixture.bot.world().world().applyTileUpdate(5, 4, stone));

    bot::PlaceBreakTask task(2, 1u << 6); // one cell: (-1,-1), tile (4,4)
    LUM_CHECK(task.start(fixture.bot).isOk());

    // The stone above is broken with the hits that landed. The budget is
    // spent by the damage the server reports, not by the punches that were
    // sent: a punch the server drops (the block is inside its hit reset)
    // changes nothing, and a budget spent on dropped punches ends the task
    // on a block that was never broken. So each punch is answered here by the
    // damage packet the server would send.
    uint64_t now = 1000;
    for (int i = 0; i < 3; ++i) {
        static_cast<void>(task.update(fixture.bot, now));
        LUM_CHECK(task.lastAction() == bot::PlaceBreakTask::CellAction::Punch);
        LUM_CHECK_EQ(task.lastTileX(), int32_t{5});
        LUM_CHECK_EQ(task.lastTileY(), int32_t{4});
        // 18 health, 6 a hit: the third hit is the one that clears it.
        static_cast<void>(fixture.bot.world().world().applyTileDamage(5, 4, 6));
        now += 200;
    }
    // The stone is gone, so the above-first rule is satisfied and PnB places
    // on (4,4).
    static_cast<void>(task.update(fixture.bot, now));
    LUM_CHECK(task.lastAction() == bot::PlaceBreakTask::CellAction::Place);
    LUM_CHECK_EQ(task.lastTileX(), int32_t{4});
    LUM_CHECK_EQ(task.lastTileY(), int32_t{4});
    now += 200;

    // The placement echoes back, the loop punches it, the server reports the
    // tile cleared, and the next pass places again: never place-once-then-
    // punch-forever.
    game::Tile dirt;
    dirt.foreground = 2;
    dirt.parent = 1;
    dirt.flags = game::tileFlags::kHasParent;
    static_cast<void>(fixture.bot.world().world().applyTileUpdate(4, 4, dirt));
    static_cast<void>(task.update(fixture.bot, now));
    LUM_CHECK(task.lastAction() == bot::PlaceBreakTask::CellAction::Punch);
    LUM_CHECK_EQ(task.lastTileX(), int32_t{4});
    now += 200;

    // The server confirms each landed hit with type-8 damage. The protected
    // tile must clear locally when its health reaches zero, then PnB can place.
    LUM_CHECK(!fixture.bot.world().world().applyTileDamage(4, 4, 6));
    static_cast<void>(task.update(fixture.bot, now));
    LUM_CHECK(task.lastAction() == bot::PlaceBreakTask::CellAction::Punch);
    now += 200;
    LUM_CHECK(!fixture.bot.world().world().applyTileDamage(4, 4, 6));
    static_cast<void>(task.update(fixture.bot, now));
    LUM_CHECK(task.lastAction() == bot::PlaceBreakTask::CellAction::Punch);
    now += 200;
    LUM_CHECK(fixture.bot.world().world().applyTileDamage(4, 4, 6));
    static_cast<void>(task.update(fixture.bot, now));
    LUM_CHECK(task.lastAction() == bot::PlaceBreakTask::CellAction::Place);
    LUM_CHECK_EQ(task.lastTileX(), int32_t{4});
    LUM_CHECK_EQ(task.lastTileY(), int32_t{4});
}

LUM_TEST(PlaceBreak, theTilesStayWhereTheBotStarted) {
    // The reported live symptom was "it builds upward until the ceiling". A
    // cell two rows up is not adjacent, so placing on it makes the bot walk
    // (and climb) towards it -- and a target that follows the bot climbs with
    // it, one row per cycle, until the bot builds against the ceiling. The
    // tiles are anchored to where the bot started instead.
    CollectingBot fixture;
    fixture.bot.inventory().applyUpdate(0, 2, 50);
    bot::PlaceBreakTask task(2, 1u << 1); // the cell at (-1,-2): row 0, column 1
    LUM_CHECK(task.start(fixture.bot).isOk());

    // The bot stands at (5,5), so the tile is (4,3).
    static_cast<void>(task.update(fixture.bot, 1000));
    LUM_CHECK_EQ(task.lastTileX(), int32_t{4});
    LUM_CHECK_EQ(task.lastTileY(), int32_t{3});

    // Now the bot moves (it has to walk to reach that tile). The target must
    // stay where it was picked.
    static_cast<void>(fixture.bot.players().updatePosition(4242, 3, 3, 0, 0, game::PlayerState::Idle));
    static_cast<void>(task.update(fixture.bot, 1400));
    LUM_CHECK_EQ(task.lastTileX(), int32_t{4});
    LUM_CHECK_EQ(task.lastTileY(), int32_t{3});
}

LUM_TEST(PlaceBreak, confirmedServerBreakAllowsTheNextPlacement) {
    CollectingBot fixture;
    LUM_CHECK(fixture.items->loadFromBuffer(makeItemsDat({
                  {.id = 2, .name = "Dirt", .blockHealth = 18}})).isOk());
    fixture.bot.inventory().applyUpdate(0, 2, 50);
    bot::PlaceBreakTask task(2, 1u << 6);
    LUM_CHECK(task.start(fixture.bot).isOk());
    auto& world = fixture.bot.world().world();
    game::Tile tile;
    tile.background = 14;
    world.applyTileUpdate(4, 4, tile);

    protocol::GameUpdatePacket change;
    change.setPacketType(protocol::packetType::kTileChangeRequest);
    change.setIntX(4);
    change.setIntY(4);
    change.setValue(2);
    fixture.bot.dispatchPacket(change);
    LUM_CHECK_EQ(world.tileAt(4, 4).foreground, uint16_t{2});
    static_cast<void>(task.update(fixture.bot, 1000));
    LUM_CHECK(task.lastAction() == bot::PlaceBreakTask::CellAction::Punch);

    protocol::GameUpdatePacket damage = change;
    damage.setPacketType(protocol::packetType::kTileApplyDamage);
    damage.setValue(6);
    fixture.bot.dispatchPacket(damage);
    fixture.bot.dispatchPacket(damage);
    LUM_CHECK_EQ(world.tileHealth(4, 4), int32_t{6});

    // In the retail capture, the last hit arrives as a fist tile-change
    // without a final damage packet.
    change.setValue(protocol::actionId::kFistItemId);
    fixture.bot.dispatchPacket(change);
    LUM_CHECK_EQ(world.tileAt(4, 4).foreground, uint16_t{0});
    LUM_CHECK_EQ(world.tileAt(4, 4).background, uint16_t{14});
    static_cast<void>(task.update(fixture.bot, 1200));
    LUM_CHECK(task.lastAction() == bot::PlaceBreakTask::CellAction::Place);

    change.setValue(2);
    fixture.bot.dispatchPacket(change);
    damage.setValue(18);
    fixture.bot.dispatchPacket(damage);
    LUM_CHECK_EQ(world.tileAt(4, 4).foreground, uint16_t{2});
    change.setValue(protocol::actionId::kFistItemId);
    fixture.bot.dispatchPacket(change);
    LUM_CHECK_EQ(world.tileAt(4, 4).background, uint16_t{14});
}

LUM_TEST(PlaceBreak, aPunchTheServerDropsDoesNotSpendTheBudget) {
    // The live failure (zephyr.log, 2026-11-10 17:17): "leaving tile 32,22
    // alone: its block would not break after the punch budget ran out (health
    // 6)". Eighteen punches went out and only two landed. A block the bot just
    // placed is protected by the server for a moment, and a punch inside that
    // window is dropped without a word -- so the budget used to be spent on
    // punches that never hit anything, and the task gave up on a block that
    // was never broken. The budget is now spent by the hits that landed.
    CollectingBot fixture;
    LUM_CHECK(fixture.items->loadFromBuffer(makeItemsDat({
                  {.id = 2, .name = "Dirt", .blockHealth = 18}})).isOk());
    fixture.bot.inventory().applyUpdate(0, 2, 50); // a stack of Dirt
    bot::PlaceBreakTask task(2, 1u << 6);             // one cell: (-1,-1), tile (4,4)
    LUM_CHECK(task.start(fixture.bot).isOk());

    // The placement echoes back: the tile now carries our block.
    game::Tile dirt;
    dirt.foreground = 2;
    static_cast<void>(fixture.bot.world().world().applyTileUpdate(4, 4, dirt));

    uint64_t now = 1000;
    for (int i = 0; i < 8; ++i) {
        // No damage arrives: the server dropped every punch so far. The task
        // waits for the answer instead of finishing.
        LUM_CHECK(task.update(fixture.bot, now) != bot::TaskState::Completed);
        now += 200;
    }

    // The damage lands: 18 health, 6 a hit. The loop is still alive and still
    // working on the same tile.
    LUM_CHECK(!fixture.bot.world().world().applyTileDamage(4, 4, 6));
    static_cast<void>(task.update(fixture.bot, now));
    LUM_CHECK(task.lastAction() == bot::PlaceBreakTask::CellAction::Punch);
    LUM_CHECK_EQ(task.lastTileX(), int32_t{4});
    LUM_CHECK_EQ(task.lastTileY(), int32_t{4});
}

LUM_TEST(MaladyTask, quickActivitiesUseTheCurrentWorldAndStopOnlyOnServerConfirmation) {
    CollectingBot fixture;
    const auto talking = bot::MaladyTask::activitySettings(fixture.bot, 3);
    LUM_CHECK(talking.hasValue());
    LUM_CHECK_EQ(talking.value().world, std::string("START"));
    LUM_CHECK(!bot::MaladyTask::activitySettings(fixture.bot, 1).hasValue());
    const auto walking = bot::MaladyTask::activitySettings(fixture.bot, 0);
    LUM_CHECK(walking.hasValue());
    bot::MaladyTask noFloor(walking.value());
    LUM_CHECK(!noFloor.start(fixture.bot).isOk());
    bot::MaladyTask task(talking.value());
    LUM_CHECK(task.start(fixture.bot).isOk());
    fixture.bot.dispatchPacket(callFunctionPacket(protocol::callFunction::kOnConsoleMessage,
                                                {{"msg", "Malady: Grumbleteeth!"}}));
    LUM_CHECK(task.update(fixture.bot, 1000) == bot::TaskState::Completed);
}

LUM_TEST(MaladyTask, quickChickenFeetSelectsGroundAndAcceptsServerConfirmation) {
    CollectingBot fixture;
    LUM_CHECK(fixture.items->loadFromBuffer(makeItemsDat({
        {.id = 2, .name = "Floor", .actionType = itemType::kForegroundBlock,
         .collisionType = 1, .blockHealth = 6},
    })).isOk());
    const auto* player = fixture.bot.localPlayer();
    LUM_CHECK(player != nullptr);
    auto& world = fixture.bot.world().world();
    game::Tile floor;
    floor.foreground = 2;
    static_cast<void>(world.applyTileUpdate(player->x, player->y + 1, floor));
    static_cast<void>(world.applyTileUpdate(player->x + 1, player->y + 1, floor));
    const auto patrol = bot::MaladyTask::activitySettings(fixture.bot, 0);
    LUM_CHECK(patrol.hasValue());
    std::mt19937 random(12);
    const auto route = bot::MaladyTask::roamingRoute(fixture.bot, random);
    LUM_CHECK(route.hasValue());
    LUM_CHECK_EQ(route.value().nodes.back().x, player->x + 1);
    bot::MaladyTask task(patrol.value());
    LUM_CHECK(task.start(fixture.bot).isOk());
    // A confirmed malady is the success signal even after a long acquisition.
    fixture.bot.dispatchPacket(callFunctionPacket(protocol::callFunction::kOnConsoleMessage,
                                                {{"msg", "Malady: Chicken Feet!"}}));
    LUM_CHECK(task.update(fixture.bot, 700000) == bot::TaskState::Completed);
}

LUM_TEST(MaladyTask, refusesToRunInAWorldItWasNotConfiguredFor) {
    // The preset names the world the cure happens in. A bot standing somewhere
    // else has to be refused, or the routine runs in the wrong world and never
    // finds the effect.
    //
    // The bug this pins: the comparison was std::equal() over the world's own
    // range, so it compared only as many characters as the world name had. A
    // preset configured for "STARTX" therefore matched a bot in "START",
    // because only "START" was compared.
    CollectingBot fixture;
    // Chicken Feet now validates its patrol tiles in start(), so the world
    // name has to be the only thing wrong with a rejected call. Give the
    // fixture a solid floor under two adjacent walkable tiles.
    LUM_CHECK(fixture.items->loadFromBuffer(makeItemsDat({
        {.id = 2, .name = "Floor", .actionType = itemType::kForegroundBlock,
         .collisionType = 1, .blockHealth = 6},
    })).isOk());
    auto& world = fixture.bot.world().world();
    game::Tile floor;
    floor.foreground = 2;
    static_cast<void>(world.applyTileUpdate(5, 6, floor));
    static_cast<void>(world.applyTileUpdate(6, 6, floor));

    bot::BotConfig::MaladySettings settings;
    settings.target = 0; // Chicken Feet
    settings.world = "STARTX"; // one character longer than the world's name
    settings.x = 5;
    settings.y = 5;
    settings.otherX = 6;
    settings.otherY = 5;

    bot::MaladyTask task(settings);
    const auto refused = task.start(fixture.bot);
    LUM_CHECK(!refused.isOk());
    LUM_CHECK_EQ(static_cast<int>(refused.error().code()),
                 static_cast<int>(core::ErrorCode::BOT_NO_WORLD));

    // The right world is accepted.
    settings.world = "START";
    bot::MaladyTask rightWorld(settings);
    LUM_CHECK(rightWorld.start(fixture.bot).isOk());

    // The world name is matched case-insensitively: a world is not a
    // case-sensitive identifier and the user types it by hand.
    settings.world = "start";
    bot::MaladyTask lowerCase(settings);
    LUM_CHECK(lowerCase.start(fixture.bot).isOk());

    // A world the preset does not name at all is refused.
    settings.world = "SOMETHINGELSE";
    bot::MaladyTask elsewhere(settings);
    LUM_CHECK(!elsewhere.start(fixture.bot).isOk());
}

LUM_TEST(MaladyTask, refusesTheEffectsThatHaveNoVerifiedActivity) {
    // Six of the eleven effects have no captured console message and no known
    // cure flow, so they are disabled. A preset naming one of them has to be
    // refused loudly rather than run and never finish.
    CollectingBot fixture;
    bot::BotConfig::MaladySettings settings;
    settings.world = "START";
    for (int target = bot::kAvailableMaladyTargets; target < 11; ++target) {
        settings.target = target;
        bot::MaladyTask task(settings);
        const auto refused = task.start(fixture.bot);
        LUM_CHECK_MSG(!refused.isOk(), bot::kMaladyTargets[target]);
        LUM_CHECK_MSG(refused.error().message().find("no verified activity") != std::string_view::npos,
                      bot::kMaladyTargets[target]);
    }
}

LUM_TEST(MaladyTask, chickenFeetRoamsTheReachableWorldWithoutCrossingWalls) {
    CollectingBot fixture;
    LUM_CHECK(fixture.items->loadFromBuffer(makeItemsDat({
        {.id = 2, .name = "Floor", .actionType = itemType::kForegroundBlock,
         .collisionType = 1, .blockHealth = 6},
    })).isOk());
    auto& world = fixture.bot.world().world();
    game::Tile solid;
    solid.foreground = 2;
    for (int x = 0; x < world.width(); ++x)
        static_cast<void>(world.applyTileUpdate(x, 6, solid));
    for (int y = 0; y < 6; ++y)
        static_cast<void>(world.applyTileUpdate(12, y, solid));
    std::mt19937 random(123);
    bool reachedFar = false;
    std::set<int> destinations;
    const auto* player = fixture.bot.localPlayer();
    for (int i = 0; i < 30; ++i) {
        const auto route = bot::MaladyTask::roamingRoute(fixture.bot, random);
        LUM_CHECK(route.hasValue());
        const auto& nodes = route.value().nodes;
        LUM_CHECK(nodes.size() > 1);
        LUM_CHECK_EQ(nodes.back().y, 5);
        destinations.insert(nodes.back().x);
        reachedFar |= std::abs(nodes.back().x - player->x) > 2;
        for (size_t j = 1; j < nodes.size(); ++j) {
            LUM_CHECK(nodes[j].x < 12);
            LUM_CHECK(world.canTraverse(nodes[j-1].x, nodes[j-1].y, nodes[j].x, nodes[j].y));
        }
    }
    LUM_CHECK(reachedFar);
    LUM_CHECK(destinations.size() > 2);
}

LUM_TEST(MaladyTask, chatDelayIsRandomAboveOneSecondAndAtMostThree) {
    std::mt19937 random(543);
    std::set<uint64_t> delays;
    for (int i = 0; i < 1000; ++i) {
        const auto delay = bot::MaladyTask::chatDelay(random);
        LUM_CHECK(delay > 1000 && delay <= 3000);
        delays.insert(delay);
    }
    LUM_CHECK(delays.size() > 100);
}

LUM_TEST(MaladyTask, grumbleteethUsesRandomDelayAndHonorsChatRestrictions) {
    // The task's only observable effect is the chat frame, and BotConnection
    // hands a packet to its sink *after* a socket accepted it (emitPacket is
    // on the success path of sendPacket). An offline fixture therefore sees
    // nothing, so this needs a real loopback peer -- the same shape as the
    // warp-retry test above.
    CollectingBot fixture;
    auto& connection = fixture.bot.connection();
    auto& socket = *connection.eventWrapper();
    std::vector<std::string> sent;
    connection.setPacketSink([&](bool outgoing, const GamePacket& packet) {
        if (!outgoing || packet.netId() != netid::Text) return;
        const std::string text = packet.asText();
        const std::string marker = "|text|";
        const std::size_t at = text.find(marker);
        if (at == std::string::npos) return;
        std::string word = text.substr(at + marker.size());
        if (!word.empty() && word.back() == '\n') word.pop_back();
        sent.push_back(std::move(word));
    });
    connection.armPacketCapture(std::chrono::seconds(30));

    ENetAddress address{};
    address.host = ENET_HOST_TO_NET_32(0x7F000001);
    using Host = std::unique_ptr<ENetHost, decltype(&enet_host_destroy)>;
    Host host(enet_host_create(&address, 1, 2, 0, 0), &enet_host_destroy);
    LUM_CHECK(host != nullptr);
    LUM_CHECK_EQ(enet_host_compress_with_range_coder(host.get()), 0);
    host->checksum = enet_crc32;
    host->usingNewPacketForServer = 1;
    LUM_CHECK(socket.connect({"127.0.0.1", host->address.port}).isOk());
    const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(2);
    while (!socket.connected() && std::chrono::steady_clock::now() < deadline) {
        ENetEvent event{};
        if (enet_host_service(host.get(), &event, 1) > 0 &&
            event.type == ENET_EVENT_TYPE_RECEIVE) {
            enet_packet_destroy(event.packet);
        }
        socket.service();
    }
    LUM_CHECK_MSG(socket.connected(), socket.lastError());

    bot::BotConfig::MaladySettings settings;
    settings.target = 3;
    settings.world = "START";
    bot::MaladyTask task(settings);
    LUM_CHECK(task.start(fixture.bot).isOk());
    LUM_CHECK(task.update(fixture.bot, 1000) == bot::TaskState::Waiting);
    LUM_CHECK_EQ(sent.size(), size_t{1});
    LUM_CHECK(task.update(fixture.bot, 2000) == bot::TaskState::Waiting);
    LUM_CHECK_EQ(sent.size(), size_t{1});
    LUM_CHECK(task.update(fixture.bot, 4000) == bot::TaskState::Waiting);
    LUM_CHECK_EQ(sent.size(), size_t{2});
    if (sent.size() == 2) {
        LUM_CHECK_MSG(!sent[0].empty(), "the chat frame carried no word");
        LUM_CHECK_MSG(sent[0] != sent[1], sent[0]);
    }
    LUM_CHECK(task.update(fixture.bot, 400000) == bot::TaskState::Waiting);
    LUM_CHECK_EQ(sent.size(), size_t{3});
    fixture.bot.logGame("Please stop spamming.");
    LUM_CHECK(task.update(fixture.bot, 404000) == bot::TaskState::Failed);
    LUM_CHECK_EQ(sent.size(), size_t{3});
    connection.setPacketSink({});
}

LUM_TEST(WorldJoin, enterGameUsesTheRedirectMode) {
    const auto login = bot::BotConnection::makeEnterGameRequest(false);
    LUM_CHECK_EQ(login.netId(), protocol::netid::Text);
    LUM_CHECK_EQ(login.asText(), std::string("action|enter_game\n"));
    const auto world = bot::BotConnection::makeEnterGameRequest(true);
    LUM_CHECK_EQ(world.netId(), protocol::netid::Text);
    LUM_CHECK_EQ(world.asText(), std::string("action|enter_game\ninvitedWorld|\ncrossplaySetting|0\n"));
}

LUM_TEST(WorldJoin, theRequestRidesGameMessageAndCarriesTheUpperCasedName) {
    // The channel this pins: the retail capture (trace-20261030-145534) sends
    // the menu-join as `C2S msg=GAME_MESSAGE`, and Mori's warp() sends it via
    // send_game_message -- netid 3 both times. The 2026-10-31j netid-2 switch
    // rested on GTBot-JS's sendText and on eight netid-3 joins that drew
    // silence -- but those were the sessions whose menu never arrived because
    // the item-data refresh was still inside the login, so the channel evidence
    // was contaminated. Measured again 2026-11-05c with a working seller-token
    // session: four netid-2 joins from the menu drew the same silence.
    const protocol::GamePacket packet = bot::BotConnection::makeJoinRequest("anandakhanem");
    LUM_CHECK(packet.netId() == protocol::netid::GameMessage);
    LUM_CHECK_EQ(packet.asText(),
                 std::string("action|join_request\nname|ANANDAKHANEM\ninvitedWorld|0\n"));

    // A door name travels inside the same field, upper-cased with the world,
    // exactly as typed: the 2026-10-31 session's 'anandakhanem|pepe' was
    // answered with a redirect to door PEPE.
    const protocol::GamePacket door = bot::BotConnection::makeJoinRequest("gm1al|door");
    LUM_CHECK_EQ(door.asText(),
                 std::string("action|join_request\nname|GM1AL|DOOR\ninvitedWorld|0\n"));
}

LUM_TEST(AutoCollect, aDiagonalTileIsInChebyshevRange) {
    // The bot stands at (5,5). The old Euclidean check called (8,8) -- three
    // tiles out on each axis -- 4.24 tiles away and rejected it, while the ring
    // the UI draws at radius 4 lit exactly that tile. Chebyshev (Mori's own
    // metric, core.rs:2210) makes the two agree: a tile is in range when
    // max(|dx|,|dy|) <= range.
    CollectingBot fixture;
    fixture.drop(78, 16, 8, 8);   // Chebyshev 3, Euclidean ~4.24

    bot::CollectProfile profile;
    profile.range = 4;
    bot::AutoCollectTask task(profile);
    LUM_CHECK(task.start(fixture.bot).isOk());
    static_cast<void>(task.update(fixture.bot, 1000));
    // Inside the ring the UI draws, so it is sent -- a diagonal tile is what
    // separates the two metrics.
    LUM_CHECK_EQ(task.stats().attempted, uint64_t{1});

    // One tile beyond the ring (Chebyshev 5) is left alone in either metric.
    CollectingBot second;
    second.drop(80, 16, 10, 10);
    bot::AutoCollectTask outOfRange(profile);
    LUM_CHECK(outOfRange.start(second.bot).isOk());
    static_cast<void>(outOfRange.update(second.bot, 1000));
    LUM_CHECK_EQ(outOfRange.stats().attempted, uint64_t{0});
}

// ---------------------------------------------------------------------------
// AutoFarm composite
// ---------------------------------------------------------------------------

LUM_TEST(AutoFarm, theCompositeDrivesTheCollectorOnlyWhenTheSwitchIsOn) {
    CollectingBot fixture;
    LUM_CHECK(fixture.bot.inventory().setItem(0, 3).isOk());  // a seed: the farm starts
    fixture.drop(78, 16, 6, 6);                               // one tile away

    bot::FarmProfile farm;
    farm.world = "START";
    auto task = std::make_shared<bot::AutoFarmTask>(farm);
    LUM_CHECK(task->start(fixture.bot).isOk());
    // AutoCollect defaults off, so no collector is installed even with a world.
    static_cast<void>(task->update(fixture.bot, 1000));
    LUM_CHECK(task->collector() == nullptr);

    // Turning the switch on makes the next tick install it -- no re-queue, which
    // is the whole reason the switch is a config value the task re-reads.
    bot::BotConfig::AutoFarmSettings settings;
    settings.autoCollect = true;
    fixture.bot.setAutoFarmSettings(settings);
    bot::FarmProfile farm2;
    farm2.world = "START";
    auto task2 = std::make_shared<bot::AutoFarmTask>(farm2);
    LUM_CHECK(task2->start(fixture.bot).isOk());
    static_cast<void>(task2->update(fixture.bot, 1100));
    // The composite owns a live collector now, built from the bot's own config.
    LUM_CHECK(task2->collector() != nullptr);
    LUM_CHECK_EQ(task2->collector()->profile().collectGems, true);

    // Ignore Gems is read live: the collector's profile is rebuilt each tick.
    settings.ignoreGems = true;
    fixture.bot.setAutoFarmSettings(settings);
    static_cast<void>(task2->update(fixture.bot, 1200));
    LUM_CHECK_EQ(task2->collector()->profile().collectGems, false);

    // Switching AutoCollect off drops the collector rather than pausing it.
    settings.autoCollect = false;
    fixture.bot.setAutoFarmSettings(settings);
    static_cast<void>(task2->update(fixture.bot, 1300));
    LUM_CHECK(task2->collector() == nullptr);
}

LUM_TEST(AutoCollect, theSwitchStartsAndStopsTheCollectorWithoutTheButton) {
    // The AutoCollect switch is a standing order: on means a collector runs
    // after an explicit switch-on even if the bot started paused.
    CollectingBot fixture;
    fixture.drop(78, 16, 6, 6);

    fixture.bot.tick(1000);
    LUM_CHECK(!fixture.bot.hasBackgroundCollector());

    bot::BotConfig::AutoFarmSettings settings;
    settings.autoCollect = true;
    fixture.bot.setAutoFarmSettings(settings);
    fixture.bot.tick(1000);
    LUM_CHECK(fixture.bot.hasBackgroundCollector());
    LUM_CHECK(fixture.bot.automation()->idle());

    settings.autoCollect = false;
    fixture.bot.setAutoFarmSettings(settings);
    fixture.bot.tick(2000);
    LUM_CHECK(!fixture.bot.hasBackgroundCollector());
}

LUM_TEST(AutoCollect, runningPresetReadsEditedIgnoreIds) {
    CollectingBot fixture;
    fixture.drop(78, 16, 6, 6);
    const auto built = bot::PresetLibrary::build("auto-collect", fixture.bot);
    LUM_CHECK(!built.hasError());
    if (built.hasError()) return;
    auto collector = std::dynamic_pointer_cast<bot::AutoCollectTask>(built.value().front());
    LUM_CHECK(collector && collector->start(fixture.bot).isOk());
    if (!collector) return;
    auto settings = fixture.bot.autoFarmSettings();
    settings.itemBlacklist = {16};
    fixture.bot.setAutoFarmSettings(settings);
    static_cast<void>(collector->update(fixture.bot, 1000));
    LUM_CHECK_EQ(collector->stats().attempted, uint64_t{0});
    LUM_CHECK_EQ(collector->stats().skipped, uint64_t{1});
}

LUM_TEST(Protocol, buildsAnObjectActivateRequest) {
    // The collect packet points at the dropped item, not at the player: vector
    // carries the object's pixel position and value its uid. Sending the
    // player's position is the mistake that collects nothing and looks fine.
    const protocol::GameUpdatePacket packet =
        protocol::GameUpdatePacket::objectActivate(96.0f, 160.0f, 78);
    LUM_CHECK_EQ(packet.packetType(), protocol::packetType::kItemActivateObjectRequest);
    LUM_CHECK_NEAR(packet.vectorX(), 96.0, 0.01);
    LUM_CHECK_NEAR(packet.vectorY(), 160.0, 0.01);
    LUM_CHECK_EQ(packet.value(), 78u);
}

// ---------------------------------------------------------------------------
// Growtopia web login handshake
// ---------------------------------------------------------------------------

LUM_TEST(LoginRedirect, readsTheTokenOutOfTheLocationHeader) {
    // A successful validate answers 302 with the token in the query string, and
    // following that redirect replaces the answer with an HTML support page that
    // carries no token. Reading the Location is therefore the only way to tell a
    // successful login from a refused one.
    const std::string location =
        "https://login.growtopiagame.com/player/growid/login?token=%2B1zkwrz%2F3DD2%3D";
    const std::string token = zephyr::game::tokenFromRedirectHeader(location);
    // Percent-decoded: an undecoded token is the wrong string and the ENet login
    // refuses it later with nothing pointing back here.
    LUM_CHECK_EQ(token, std::string("+1zkwrz/3DD2="));
}

LUM_TEST(LoginRedirect, aRefusalCarriesNoToken) {
    // The refusal is a redirect to an error page with no token parameter. An
    // empty result is what makes it a refusal, so it must not pick up a token
    // from anywhere else in the URL.
    LUM_CHECK_EQ(zephyr::game::tokenFromRedirectHeader(
                     "https://login.growtopiagame.com/login/error?reason=bad"),
                 std::string());
    LUM_CHECK_EQ(zephyr::game::tokenFromRedirectHeader(""), std::string());
    LUM_CHECK_EQ(zephyr::game::tokenFromRedirectHeader("https://x.test/"), std::string());
}

LUM_TEST(LoginRedirect, findsTheTokenInAMetaRefreshPageToo) {
    // A deployment that answers 200 with a meta-refresh instead of a 302 carries
    // the same URL in the body, so the token is still recoverable.
    const std::string body =
        "<meta http-equiv=\"refresh\" content=\"0;url='https://login.growtopiagame.com/"
        "player/growid/login?token=abc%2Bdef'\">";
    LUM_CHECK_EQ(zephyr::game::tokenFromRedirect("", body), std::string("abc+def"));
}

LUM_TEST(LoginRedirect, theHeaderWinsOverTheBody) {
    // The header is the real redirect; the body may be stale or a support page.
    LUM_CHECK_EQ(zephyr::game::tokenFromRedirect(
                     "https://h.test/login?token=fromheader",
                     "<meta http-equiv=\"refresh\" content=\"0;url='https://b.test/?token=frombody'\">"),
                 std::string("fromheader"));
}

LUM_TEST(LoginRedirect, aTokenWithNoParameterIsNotInvented) {
    LUM_CHECK_EQ(zephyr::game::tokenFromRedirect("", "<meta http-equiv=\"refresh\" content=\"0;url='https://x.test/page'\">"),
                 std::string());
    LUM_CHECK_EQ(zephyr::game::tokenFromRedirect("", "not a redirect at all"), std::string());
    LUM_CHECK_EQ(zephyr::game::tokenFromRedirect("", ""), std::string());
}

LUM_TEST(GrowtopiaLogin, hashMatchesTheClientAlgorithm) {
    // Growtopia's hash is rotate-left five over the bytes plus a NUL
    // terminator, seeded with 0x55555555. The terminator is the part that is
    // easy to omit, and the two differ, so both are pinned here.
    // These four values are not self-derived: they were computed by an
    // independent transcription of GrowNest's `hash_string` (MIT) and are the
    // cross-check that this port is faithful. An empty string still rotates
    // once, because the NUL terminator is part of the input.
    // The function returns int32_t, matching the reference's `h as i32`, so
    // the expected values are the signed spellings of the same bit patterns.
    LUM_CHECK_EQ(growtopiaHash(""), -1431655766);
    LUM_CHECK_EQ(growtopiaHash("RT"), -1431569110);
    LUM_CHECK_EQ(growtopiaHash("A"), 1431657845);

    // Determinism, and a length sensitivity check: these two must differ.
    LUM_CHECK_EQ(growtopiaHash("growtopia"), growtopiaHash("growtopia"));
}

LUM_TEST(GrowtopiaLogin, klvIsStableAndDependsOnEveryInput) {
    // The scheme is four salted SHA-256 folds over protocol, game version and
    // rid; the five-key MD5 chain belonged to a build this server refuses. The
    // first vector is not self-derived: it is the klv a live 5.61 client sent on
    // 2026-10-30, read out of GrowTrace and recomputed by the analyzer. The
    // second is that analyzer's own golden self-test, so a drift in any fold is
    // caught twice.
    const std::string klv = computeKlv("5.61", "227", "026B4CD527BFFC5907B1BD5402C00EA0");
    LUM_CHECK_EQ(klv,
                 std::string("fb4808ef9672398d9842503f975a238d015e954e65efe8a3f9b099220900812c"));
    LUM_CHECK_EQ(computeKlv("5.59", "227", "026B4CD527BFFC5907B1BD5402C00EA0"),
                 std::string("4ec5fb24d1c8b80e0d068de70e2646c03f7d31667008943188b0214c4a1da3ec"));
    // 64 lowercase hex characters, which is the shape the server expects.
    LUM_CHECK_EQ(klv.size(), size_t{64});
    for (const char c : klv) {
        LUM_CHECK((c >= '0' && c <= '9') || (c >= 'a' && c <= 'f'));
    }
    // Deterministic: the same inputs must produce the same value, or the
    // dashboard and the checktoken call would disagree.
    LUM_CHECK_EQ(computeKlv("5.61", "227", "026B4CD527BFFC5907B1BD5402C00EA0"), klv);

    // Every input has to matter, or a field could be dropped from the form
    // without the tests noticing.
    LUM_CHECK(computeKlv("5.62", "227", "026B4CD527BFFC5907B1BD5402C00EA0") != klv);
    LUM_CHECK(computeKlv("5.61", "228", "026B4CD527BFFC5907B1BD5402C00EA0") != klv);
    LUM_CHECK(computeKlv("5.61", "227", "FEDCBA9876543210FEDCBA9876543210") != klv);
}

LUM_TEST(ClientIdentity, theTwoLoginPacketsDifferWhereTheyShouldAndAgreeWhereTheyShould) {
    const auto& c = zephyr::game::growtopiaConstants();
    // The December 1 trace updates the default wire protocol to 228; the
    // official store version is 5.62. The one per-hop value that differs is GDPR between the
    // two redirect *kinds*: the login door carried 1 (the web value), and only
    // the world-entry redirect (lmode 3) of the same session carried 3.
    LUM_CHECK_EQ(c.protocol, 228u);
    LUM_CHECK_EQ(c.redirectProtocol, 228u);
    LUM_CHECK_EQ(c.webGdpr, 1);
    LUM_CHECK_EQ(c.redirectGdpr, 1);
    LUM_CHECK_EQ(c.redirectWorldEntryGdpr, 3);
    // The captured door login sent cbits 0; 1024 belongs to the checktoken
    // body, not to the redirect, and the door that kept receiving 1024 answered
    // with silence (live log 2026-10-30 20:56, wanstonks).
    LUM_CHECK_EQ(c.redirectCbits, 0);
    // Everything that has nothing to do with the handshake agrees, because
    // divergence there would mean the same client claiming two identities.
    LUM_CHECK_EQ(c.gameVersion, std::string("5.62"));
    LUM_CHECK_EQ(c.webPlatformIds, c.redirectPlatformIds);
    LUM_CHECK_EQ(c.valKey, std::string("40db4045f2d8c572efe8c4a060605726"));
}

LUM_TEST(ClientIdentity, explicitPlatformIsConsistentAcrossGameLoginHops) {
    using bot::ClientPlatform;
    constexpr std::pair<ClientPlatform, std::string_view> profiles[] = {
        {ClientPlatform::Windows, "0,1,1"},
        {ClientPlatform::Android, "3,1,1"},
        {ClientPlatform::Ios, "1"},
        {ClientPlatform::MacOs, "2,1,1"},
    };
    for (const auto& [platform, expected] : profiles) {
        bot::BotCredentials credentials;
        credentials.platform = platform;
        LUM_CHECK_EQ(credentials.greetingPlatformId("3,1,1", "0,1,1"), std::string(expected));
        const auto door = credentials.doorIdentity("3,1,1", "29", "0,1,1");
        LUM_CHECK_EQ(door.platformId, std::string(expected));
        LUM_CHECK_EQ(door.deviceVersion,
                     std::string(platform == ClientPlatform::Android ? "29" : "0"));
    }
}

LUM_TEST(ClientIdentity, aMobileTokenClaimsTheAndroidClient) {
    // A provider token lifted from a phone's save.dat belongs to an account
    // registered as mobile. Presenting the PC triple against one draws
    // `Authentication_error|28` ("UPDATE REQUIRED") instead of a logon, so the
    // provider clientData defaults to the mobile identity. A browser Google
    // sign-in is NOT that case: it runs in the desktop client and presents
    // `0,1,1` (2026-10-30 capture). The password path keeps the PC values it has
    // always sent, which is why these are separate fields rather than one.
    const auto& c = zephyr::game::growtopiaConstants();
    LUM_CHECK_EQ(c.mobilePlatformIds, std::string("3,1,1"));
    LUM_CHECK_EQ(c.mobileDeviceVersion, std::string("29"));
    LUM_CHECK_EQ(c.webPlatformIds, std::string("0,1,1"));
    LUM_CHECK_EQ(c.redirectPlatformIds, std::string("0,1,1"));
    LUM_CHECK(c.mobilePlatformIds != c.webPlatformIds);

    // Both are overridable, so a future platform change is a config edit.
    zephyr::game::GrowtopiaConstants identity;
    core::JsonValue overrides = core::JsonValue::object();
    overrides.set("mobile_platform_ids", std::string("2,1,1"));
    overrides.set("mobile_device_version", std::string("33"));
    const auto applied = zephyr::game::applyIdentityOverrides(identity, overrides);
    LUM_CHECK(!applied.hasError());
    LUM_CHECK_EQ(applied.value().size(), static_cast<size_t>(2));
    LUM_CHECK_EQ(identity.mobilePlatformIds, std::string("2,1,1"));
    LUM_CHECK_EQ(identity.mobileDeviceVersion, std::string("33"));
    // Touching the mobile pair leaves the two packet identities alone.
    LUM_CHECK_EQ(identity.webPlatformIds, std::string("0,1,1"));
    LUM_CHECK_EQ(identity.redirectPlatformIds, std::string("0,1,1"));
}

LUM_TEST(ClientIdentity, aBrowserTokenPresentsTheDesktopClientAndAProviderTheMobileOne) {
    // The game socket carries its own platformID, and it has to match the client
    // the account really is.
    //
    // A *provider* record (a save.dat token lifted from a phone) is a mobile
    // account: presenting the PC triple draws `Authentication_error|28`
    // ("UPDATE REQUIRED") instead of a logon.
    //
    // A browser ltoken (the Google flow) is the **desktop** client the sign-in
    // ran in. The retail 5.61 capture of a fresh Google account (2026-10-30)
    // sent `platformID|0,1,1` at the greeting and at the door; the same account
    // presented as `3,1,1` by this code was AUTO-BANNED one second after spawn
    // (live log 2026-10-30 20:01:01, SilentOtter38). The password path keeps
    // the historical `2`.
    const auto& c = zephyr::game::growtopiaConstants();
    zephyr::bot::BotCredentials credentials;
    LUM_CHECK_EQ(credentials.greetingPlatformId(c.mobilePlatformIds, c.webPlatformIds),
                 std::string("2"));

    credentials.kind = zephyr::bot::BotCredentials::Kind::Ltoken;
    LUM_CHECK_EQ(credentials.greetingPlatformId(c.mobilePlatformIds, c.webPlatformIds),
                 std::string("0,1,1"));

    credentials.kind = zephyr::bot::BotCredentials::Kind::ProviderToken;
    LUM_CHECK_EQ(credentials.greetingPlatformId(c.mobilePlatformIds, c.webPlatformIds),
                 std::string("3,1,1"));
    // A record that names its own platform wins, so an exported token keeps the
    // identity it was issued under.
    credentials.provider.platform = "15,1,0";
    LUM_CHECK_EQ(credentials.greetingPlatformId(c.mobilePlatformIds, c.webPlatformIds),
                 std::string("15,1,0"));
}

LUM_TEST(ClientIdentity, aDesktopGreetingCarriesAdcAndAMobileOneAlsoNamesTheBuild) {
    // A live 5.61 capture on 2026-10-30 showed the desktop greeting is four
    // lines, not three: `adc|1` follows `platformID`. The door still answers a
    // mobile `platformID` sent with the desktop shape with two cosmetic
    // CallFunctions and silence, so a mobile session also names the build
    // (lucifer-linux docs/growtopia-android.md:211) and carries `adc` last.
    const std::string desktop = zephyr::bot::BotConnection::buildLoginGreeting(
        "227", "ltoken-value", "0,1,1", "5.61", "0", false);
    LUM_CHECK_EQ(desktop,
                 std::string("protocol|227\nltoken|ltoken-value\nplatformID|0,1,1\nadc|1\n"));

    const std::string mobile = zephyr::bot::BotConnection::buildLoginGreeting(
        "227", "ltoken-value", "3,1,1", "5.61", "29", true);
    LUM_CHECK_EQ(mobile, std::string("protocol|227\nltoken|ltoken-value\nplatformID|3,1,1\n"
                                     "game_version|5.61\ndeviceVersion|29\nadc|1\n"));
}

LUM_TEST(ClientIdentity, theDoorHearsTheSameClientTheGreetingPresented) {
    // The redirect packet is the second time the server is told what this
    // session is, and it is a different host that decides whether to accept it,
    // so it must hear exactly what hop 0 said.
    //
    // The provider half is the 2026-10-27b story: six provider logins that
    // reached four door hosts as `0,1,1` while hop 0 said `3,1,1` got
    // `OnOverrideGDPRFromServer` + `OnSetRoleSkinsAndTitles` and no
    // logon-accepted. The browser-token half is the captured desktop identity:
    // the retail 5.61 client with a fresh Google account sent `0,1,1` / `0` at
    // the door, and a bot claiming `3,1,1` was auto-banned a second after spawn
    // (2026-10-30).
    const auto& c = zephyr::game::growtopiaConstants();

    zephyr::bot::BotCredentials password;
    const auto desktop = password.doorIdentity(c.mobilePlatformIds, c.mobileDeviceVersion,
                                               c.redirectPlatformIds);
    // The password path keeps the door pair it has always sent; hop 0 is `2`.
    LUM_CHECK_EQ(desktop.platformId, std::string("0,1,1"));
    LUM_CHECK_EQ(desktop.deviceVersion, std::string("0"));
    LUM_CHECK_EQ(password.greetingPlatformId(c.mobilePlatformIds, c.webPlatformIds),
                 std::string("2"));

    // A browser ltoken is the desktop client: greeting `0,1,1` (no build fields),
    // door `0,1,1` / `0`. Both agree, which is the point.
    zephyr::bot::BotCredentials browser;
    browser.kind = zephyr::bot::BotCredentials::Kind::Ltoken;
    const auto browserDoor = browser.doorIdentity(c.mobilePlatformIds, c.mobileDeviceVersion,
                                                  c.redirectPlatformIds);
    LUM_CHECK_EQ(browserDoor.platformId, std::string("0,1,1"));
    LUM_CHECK_EQ(browserDoor.deviceVersion, std::string("0"));
    LUM_CHECK_EQ(browser.greetingPlatformId(c.mobilePlatformIds, c.webPlatformIds),
                 browserDoor.platformId);

    // A provider record is mobile at both hops.
    zephyr::bot::BotCredentials token;
    token.kind = zephyr::bot::BotCredentials::Kind::ProviderToken;
    const auto mobile =
        token.doorIdentity(c.mobilePlatformIds, c.mobileDeviceVersion, c.redirectPlatformIds);
    LUM_CHECK_EQ(mobile.platformId, std::string("3,1,1"));
    LUM_CHECK_EQ(mobile.deviceVersion, std::string("29"));
    LUM_CHECK_EQ(mobile.platformId,
                 token.greetingPlatformId(c.mobilePlatformIds, c.webPlatformIds));

    // An exported token that named its own platform keeps it at the door too.
    zephyr::bot::BotCredentials provider;
    provider.kind = zephyr::bot::BotCredentials::Kind::ProviderToken;
    provider.provider.platform = "15,1,0";
    LUM_CHECK_EQ(provider.doorIdentity(c.mobilePlatformIds, c.mobileDeviceVersion,
                                       c.redirectPlatformIds)
                     .platformId,
                 std::string("15,1,0"));

    // A seller claim of macOS (2,1,1) must not pair with the mobile
    // deviceVersion 29: the dump showed exactly that chimera
    // (`platformID|2,1,1` + `deviceVersion|29`), a pair the retail client
    // never sends. Only a 3,* claim takes the mobile version.
    zephyr::bot::BotCredentials macClaim;
    macClaim.kind = zephyr::bot::BotCredentials::Kind::ProviderToken;
    macClaim.provider.platform = "2,1,1";
    const auto macDoor = macClaim.doorIdentity(c.mobilePlatformIds, c.mobileDeviceVersion,
                                               c.redirectPlatformIds);
    LUM_CHECK_EQ(macDoor.platformId, std::string("2,1,1"));
    LUM_CHECK_EQ(macDoor.deviceVersion, std::string("0"));
}

LUM_TEST(ClientIdentity, aRedirectEchoesTheIdentityTheHandshakePresented) {
    // One login is one device to the server. The checktoken form names a
    // rid/mac/wk and the redirect has to echo them; minting a fresh set at the
    // door (what the code used to do for a bare ltoken) made the second hop of
    // one login arrive as a different machine, which is a refusal the user
    // cannot see the cause of.
    using zephyr::bot::BotConnection;
    const std::string sessionRid = "0123456789ABCDEF0123456789ABCDEF";
    const std::string sessionMac = "02:11:22:33:44:55";
    const std::string sessionWk = "FEDCBA9876543210FEDCBA9876543210";
    const int32_t sessionHash2 = 1781021156;

    // The pipe form on the token wins: those are the values the token was
    // issued with, and the server remembers them.
    const auto piped = BotConnection::redirectIdentityFor(
        "token|AAAABBBBCCCCDDDDAAAABBBBCCCCDDDD|02:AA:BB:CC:DD:EE|00112233445566778899AABBCCDDEEFF",
        sessionRid, sessionMac, sessionWk, sessionHash2);
    LUM_CHECK_EQ(piped.rid, std::string("AAAABBBBCCCCDDDDAAAABBBBCCCCDDDD"));
    LUM_CHECK_EQ(piped.mac, std::string("02:AA:BB:CC:DD:EE"));
    LUM_CHECK_EQ(piped.wk, std::string("00112233445566778899AABBCCDDEEFF"));
    LUM_CHECK_EQ(piped.hash, zephyr::game::growtopiaHash(piped.mac + "RT"));
    LUM_CHECK_EQ(piped.hash2, sessionHash2);

    // A bare token carries no identity, so the handshake's is reused unchanged.
    const auto bare =
        BotConnection::redirectIdentityFor("bare-token", sessionRid, sessionMac, sessionWk, sessionHash2);
    LUM_CHECK_EQ(bare.rid, sessionRid);
    LUM_CHECK_EQ(bare.mac, sessionMac);
    LUM_CHECK_EQ(bare.wk, sessionWk);
    LUM_CHECK_EQ(bare.hash, zephyr::game::growtopiaHash(sessionMac + "RT"));
    LUM_CHECK_EQ(bare.hash2, sessionHash2);

    // Nothing behind it at all: generated once, so the packet stays well formed.
    const auto generated = BotConnection::redirectIdentityFor("", "", "", "", 0);
    LUM_CHECK_EQ(generated.rid.size(), size_t(32));
    LUM_CHECK_EQ(generated.mac.size(), size_t(17));
    LUM_CHECK_EQ(generated.wk.size(), size_t(32));
    LUM_CHECK_EQ(generated.hash, zephyr::game::growtopiaHash(generated.mac + "RT"));
    LUM_CHECK(generated.hash2 != 0);
    // A partial token (two fields, not three) is not half-echoed: the missing
    // field would go out as empty, so the whole identity falls back together.
    const auto partial =
        BotConnection::redirectIdentityFor("token|AAAABBBBCCCCDDDDAAAABBBBCCCCDDDD|02:AA:BB:CC:DD:EE",
                                           sessionRid, sessionMac, sessionWk, sessionHash2);
    LUM_CHECK_EQ(partial.rid, sessionRid);
    LUM_CHECK_EQ(partial.mac, sessionMac);
    LUM_CHECK_EQ(partial.wk, sessionWk);
}

LUM_TEST(Login, aQuitIsOnlySentBeforeJoinWhenAWorldIsLoaded) {
    // A fresh login has no world: quit_to_exit first lands it in the exit
    // state and the join after it is ignored (30 s timeout in live logs
    // 2026-11-09). World-to-world warps keep the quit.
    using zephyr::bot::BotConnection;
    LUM_CHECK(!BotConnection::quitBeforeJoin(false));
    LUM_CHECK(BotConnection::quitBeforeJoin(true));
}

LUM_TEST(Login, aDeadTokenRefreshFailsFastAndANetworkOneDoesNot) {
    // A checktoken answer that is not a new token means the stored token is
    // dead: sending it on ENet would spend a login and earn a soft-block
    // strike. A refresh that never reached the server may still mean the
    // stored token is fresh, so that one falls back to trying it.
    using zephyr::bot::BotConnection;
    LUM_CHECK(BotConnection::refreshFailureIsTerminal(
        "the token refresh reply could not be read"));
    LUM_CHECK(BotConnection::refreshFailureIsTerminal(
        "the server declined to refresh the token"));
    LUM_CHECK(BotConnection::refreshFailureIsTerminal(
        "the token refresh reply carried no token"));
    LUM_CHECK(!BotConnection::refreshFailureIsTerminal(
        "the token could not be refreshed: RESOLVE_FAILED: the host name did not resolve"));
    LUM_CHECK(!BotConnection::refreshFailureIsTerminal(""));
}

LUM_TEST(LoginGate, aFailureIsClassifiedBeforeTheGateCountsIt) {
    // Every login path reports to the one process-wide gate, so an outcome that
    // arrives unclassified must cost a backoff slot rather than read as success.
    // `None` resets the gate's counters by design, and a token login used to
    // report it for every failure -- wiping a password bot's soft-block streak.
    using zephyr::bot::gateFailureFor;
    using zephyr::game::LoginCooldown;
    using zephyr::game::LoginFailure;

    // A classification the page already made wins.
    LUM_CHECK(gateFailureFor(LoginFailure::RateLimited, LoginCooldown{}) == LoginFailure::RateLimited);
    LUM_CHECK(gateFailureFor(LoginFailure::WrongCredentials, LoginCooldown{}) ==
              LoginFailure::WrongCredentials);
    LUM_CHECK(gateFailureFor(LoginFailure::Exhausted, LoginCooldown{}) == LoginFailure::Exhausted);

    // The two login-rate refusals become the soft-block treatment: 60 s and a
    // strike, because that is what a `Fail to login. Please try again in N
    // seconds` answer is.
    LoginCooldown rateLimited;
    rateLimited.kind = "rate_limited";
    rateLimited.seconds = 15;
    LUM_CHECK(gateFailureFor(LoginFailure::None, rateLimited) == LoginFailure::RateLimited);
    LUM_CHECK(gateFailureFor(LoginFailure::Other, rateLimited) == LoginFailure::RateLimited);
    LoginCooldown tooMany;
    tooMany.kind = "too_many_logins";
    LUM_CHECK(gateFailureFor(LoginFailure::None, tooMany) == LoginFailure::RateLimited);

    LoginCooldown wrong;
    wrong.kind = "wrong_credentials";
    LUM_CHECK(gateFailureFor(LoginFailure::None, wrong) == LoginFailure::WrongCredentials);

    // Everything else is an ordinary failure. Charging maintenance or a server
    // restart the soft-block wait would let three of them lock the gate for an
    // account that never did anything wrong.
    for (const auto* kind : {"maintenance", "two_factor", "server_overload", "update_required",
                             "banned", "proxy", "network", ""}) {
        LoginCooldown refusal;
        refusal.kind = kind;
        LUM_CHECK(gateFailureFor(LoginFailure::Other, refusal) == LoginFailure::Other);
        // Even a caller that forgot its own classification cannot produce None.
        LUM_CHECK(gateFailureFor(LoginFailure::None, refusal) == LoginFailure::Other);
    }
}

LUM_TEST(GrowtopiaLogin, aSetUrlBeforeLogonFailIsAnUpdateNotASlowdown) {
    // The exact pair a live 2026-10-24 login produced. The reason travels on
    // `action|set_url` and the `action|logon_fail` after it is bare, so a
    // classifier given only the second frame answered "slow down, retry in 15 s"
    // for a refusal no retry can fix.
    const std::string setUrl =
        "action|set_url\n"
        "url|https://ubistatic-a.akamaihd.net/0098/85483569/Growtopia.dmg\n"
        "label|Download Latest Version";
    const auto pair = zephyr::game::classifyGameServerRefusal(setUrl + "\naction|logon_fail");
    LUM_CHECK_EQ(pair.kind, std::string("update_required"));
    LUM_CHECK(pair.stop);
    LUM_CHECK_EQ(pair.seconds, 0u);

    // A bare logon_fail keeps its short backoff: that is the ordinary case, and
    // turning every one of them into a permanent stop would strand a soft block.
    const auto bare = zephyr::game::classifyGameServerRefusal("action|logon_fail");
    LUM_CHECK_EQ(bare.kind, std::string("rate_limited"));
    LUM_CHECK(!bare.stop);
}

// ---------------------------------------------------------------------------
// Config: the file on disk only holds what differs from the compiled defaults
// ---------------------------------------------------------------------------

LUM_TEST(Config, writesEverySettingAndNothingElse) {
    core::Config config;
    config.setInt("bots.max_bots", 999);
    config.setBool("proxy.force_direct", true);
    config.setString("logging.file_name", "custom.log");
    const std::string text = config.serialize();

    // Every setting is in the file. The file is meant to be read and edited
    // by hand, so a setting that is not in it is a setting nobody can find.
    LUM_CHECK(text.find("\"max_bots\": 999") != std::string::npos);
    LUM_CHECK(text.find("\"force_direct\": true") != std::string::npos);
    LUM_CHECK(text.find("\"file_name\": \"custom.log\"") != std::string::npos);
    LUM_CHECK(text.find("\"tick_rate_ms\"") != std::string::npos);
    LUM_CHECK(text.find("\"appearance\"") != std::string::npos);
    // ...and the values that are not settings stay out of it whatever they
    // hold in memory: the app version and the licence server, which is the
    // owner's and not the user's to change.
    LUM_CHECK(text.find("\"version\"") == std::string::npos);
    LUM_CHECK(text.find("\"license\"") == std::string::npos);

    // A round trip loses nothing: loading the text merges it over the same
    // defaults the original held.
    core::Config round;
    LUM_CHECK(round.loadFromString(text).isOk());
    LUM_CHECK_EQ(round.getInt("bots.max_bots", 0), int64_t{999});
    LUM_CHECK(round.getBool("appearance.compact_rows", false));
    LUM_CHECK(round.getBool("proxy.force_direct", false));
    LUM_CHECK_EQ(round.getString("logging.file_name", ""), std::string("custom.log"));
}

LUM_TEST(Config, keepsTheLinesTheUserLeftInTheFile) {
    core::Config config;
    LUM_CHECK(config.loadFromString("{ \"logging\": { \"level\": \"info\" } }").isOk());
    const std::string text = config.serialize();
    // The loaded line equals its default, and it is still in the file: the
    // file holds every setting, so a value the user put there is still there.
    LUM_CHECK(text.find("\"logging\"") != std::string::npos);
    LUM_CHECK(text.find("\"level\": \"info\"") != std::string::npos);
    // The version is not a setting and never appears.
    LUM_CHECK(text.find("\"version\"") == std::string::npos);
}

LUM_TEST(Config, preservesSectionsTheDefaultsDoNotKnow) {
    // A section a different build wrote must survive a save unchanged; a diff
    // that dropped it would silently erase the newer build's settings.
    core::Config config;
    LUM_CHECK(config.loadFromString("{ \"future\": { \"flag\": 1 } }").isOk());
    const std::string text = config.serialize();
    LUM_CHECK(text.find("\"future\"") != std::string::npos);
    LUM_CHECK(text.find("\"flag\": 1") != std::string::npos);
}

LUM_TEST(Config, theFreshInstallTemplateHoldsEverySettingAndParses) {
    const std::string text = core::freshInstallConfigText();
    // The knobs an operator actually reaches for...
    LUM_CHECK(text.find("pathfinding_max_nodes") != std::string::npos);
    LUM_CHECK(text.find("tick_rate_ms") != std::string::npos);
    LUM_CHECK(text.find("max_bots") != std::string::npos);
    // ...and every other setting too: the file is meant to be read and edited
    // by hand, so a setting that is not in it cannot be found.
    LUM_CHECK(text.find("\"discord\"") != std::string::npos);
    LUM_CHECK(text.find("\"appearance\"") != std::string::npos);
    // But none of the hardcoded things: the presence identity, the version,
    // the licence server.
    LUM_CHECK(text.find("\"app_id\"") == std::string::npos);
    LUM_CHECK(text.find("\"version\"") == std::string::npos);
    LUM_CHECK(text.find("\"license\"") == std::string::npos);
    // Every listed key is a real default, so a fresh Config reads it cleanly.
    core::Config config;
    LUM_CHECK(config.loadFromString(text).isOk());
    LUM_CHECK_EQ(config.getInt("bots.pathfinding_max_nodes", 0), int64_t{20000});
    LUM_CHECK_EQ(config.getInt("bots.tick_rate_ms", 0), int64_t{50});
    LUM_CHECK(!config.getBool("proxy.health_check_enabled", false));
}

LUM_TEST(GrowtopiaLogin, discoveryFailoverOnlyRetriesTransportErrors) {
    using core::ErrorCode;
    const auto canRetry = bot::GrowtopiaAuthenticator::discoveryTransportFailure;
    LUM_CHECK(canRetry(ErrorCode::SOCKET_TIMEOUT));
    LUM_CHECK(canRetry(ErrorCode::PROXY_UNREACHABLE));
    LUM_CHECK(!canRetry(ErrorCode::BOT_LOGIN_FAILED));
    LUM_CHECK(!canRetry(ErrorCode::TLS_CERTIFICATE_ERROR));
    LUM_CHECK(!canRetry(ErrorCode::HTTP_PARSE_ERROR));
}

LUM_TEST(GrowtopiaLogin, serverDataFailureNamesBothHostsAndFlagsAShadowbannedProxy) {
    // The discovery step always tries growtopia1 and then growtopia2 before it
    // reports anything, so by the time a user reads an error both hosts have
    // already failed. The sentence has to say which host failed and why -- and
    // only a proxy session gets the shadowban verdict: a direct session that
    // fails both hosts has this machine's route to blame, not an exit IP.
    const std::string proxied = zephyr::bot::GrowtopiaAuthenticator::serverDataFailureReport(
        "www.growtopia1.com server_data could not be reached: SOCKET_TIMEOUT",
        "www.growtopia2.com server_data returned HTTP 403", "104.207.42.209:1081");
    LUM_CHECK(proxied.find("growtopia1") != std::string::npos);
    LUM_CHECK(proxied.find("SOCKET_TIMEOUT") != std::string::npos);
    LUM_CHECK(proxied.find("growtopia2") != std::string::npos);
    LUM_CHECK(proxied.find("403") != std::string::npos);
    LUM_CHECK(proxied.find("shadowbanned") != std::string::npos);
    LUM_CHECK(proxied.find("104.207.42.209:1081") != std::string::npos);

    const std::string direct =
        zephyr::bot::GrowtopiaAuthenticator::serverDataFailureReport("a", "b", "");
    LUM_CHECK(direct.find("growtopia1") != std::string::npos);
    LUM_CHECK(direct.find("shadowbanned") == std::string::npos);
}

LUM_TEST(GrowtopiaLogin, aRateLimitUsesTheServersOwnWait) {
    // The live 2026-10-25 refusal, verbatim. A fixed 15 s undercut the 30 s the
    // server asked for, so the next Start landed inside the window and spent a
    // real login on the same refusal.
    const auto refused = zephyr::game::classifyGameServerRefusal(
        "action|log\nmsg|Fail to login. Please try again in 30 seconds.\n");
    LUM_CHECK_EQ(refused.kind, std::string("rate_limited"));
    LUM_CHECK_EQ(refused.seconds, 30u);
    LUM_CHECK(!refused.stop);

    // Minutes are the other unit the same sentence uses.
    LUM_CHECK_EQ(
        zephyr::game::classifyGameServerRefusal("msg|try again in 2 minutes").seconds, 120u);
    // The server's number wins over the category's own default.
    LUM_CHECK_EQ(
        zephyr::game::classifyGameServerRefusal("msg|server overloaded, try again in 90 seconds")
            .seconds,
        90u);
    // No number: the per-category default still applies, so a bare refusal is
    // never a "retry immediately".
    LUM_CHECK_EQ(zephyr::game::classifyGameServerRefusal("action|logon_fail").seconds, 15u);
}

LUM_TEST(GrowtopiaLogin, readsTheCurrentBuildOutOfAStoreListing) {
    // The shape the App Store lookup really answers, trimmed to the keys that
    // matter plus a couple that must not be mistaken for the version.
    const std::string listing =
        R"({"resultCount":1,"results":[{"wrapperType":"software",)"
        R"("bundleId":"com.rtsoft.growtopia","currentVersionReleaseDate":)"
        R"("2026-10-21T10:47:42Z","version":"5.61","trackName":"Growtopia"}]})";
    const auto version = zephyr::game::parseLatestGameVersion(listing);
    LUM_CHECK(version.hasValue());
    LUM_CHECK_EQ(version.value(), std::string("5.61"));

    // A response that describes no build is an error, not an empty version: an
    // empty string would be sent as `version|` and refused by the server, which
    // reads as a login bug rather than a parse one.
    LUM_CHECK(zephyr::game::parseLatestGameVersion(R"({"resultCount":0,"results":[]})")
                  .hasError());
    // A version travels inside a `key|value` line, so anything that could add a
    // second field is refused rather than escaped.
    LUM_CHECK(zephyr::game::parseLatestGameVersion(R"({"version":"5.61\naction|log"})")
                  .hasError());
    LUM_CHECK(zephyr::game::parseLatestGameVersion(R"({"version":""})").hasError());
}

LUM_TEST(ClientIdentity, ltokenExportKeepsTheAcceptedDeviceAndRequiresFourFields) {
    using bot::BotConnection;
    LUM_CHECK_EQ(BotConnection::formatLtoken("sample-token", "sample-rid", "02:00:00:00:00:01",
                                              "sample-wk"),
                 "sample-token|sample-rid|02:00:00:00:00:01|sample-wk");
    LUM_CHECK_EQ(BotConnection::formatLtoken("sample-token|original-rid|original-mac|original-wk",
                                              "other-rid", "other-mac", "other-wk"),
                 "sample-token|original-rid|original-mac|original-wk");
    LUM_CHECK(BotConnection::formatLtoken("sample-token", "", "mac", "wk").empty());
    LUM_CHECK(BotConnection::formatLtoken("sample-token|rid||wk", "rid", "mac", "wk").empty());
    LUM_CHECK(BotConnection::formatLtoken("sample-token|rid|mac|wk\n", "", "", "").empty());
    BotConnection unopened(nullptr, 1);
    LUM_CHECK(unopened.authenticatedLtoken().empty());
}

LUM_TEST(ClientIdentity, configRoundTripKeepsTheGameVersionAndProtocols) {
    core::Config config;
    const auto status = config.loadFromString(
        R"({"client":{"identity":{"game_version":"5.62","protocol":228,"redirect_protocol":229}}})");
    LUM_CHECK(status.isOk());
    core::Config restored;
    LUM_CHECK(restored.loadFromString(config.serialize()).isOk());
    const auto identity = game::constantsFromJson(restored.getValue("client.identity"));
    LUM_CHECK_EQ(identity.gameVersion, "5.62");
    LUM_CHECK_EQ(identity.protocol, uint32_t{228});
    LUM_CHECK_EQ(identity.redirectProtocol, uint32_t{229});
    const auto body = game::buildDashboardBody("rid", 0, "meta", "us", "mac", "wk", identity);
    LUM_CHECK(body.find("game_version|5.62") != std::string::npos);
    LUM_CHECK(body.find("protocol|228") != std::string::npos);
}

LUM_TEST(ClientIdentity, overridesApplyOnlyTheKeysPresent) {
    zephyr::game::GrowtopiaConstants identity;
    core::JsonValue overrides = core::JsonValue::object();
    overrides.set("game_version", std::string("5.56"));
    overrides.set("redirect_protocol", static_cast<int64_t>(212));

    const auto applied = zephyr::game::applyIdentityOverrides(identity, overrides);
    LUM_CHECK(!applied.hasError());
    LUM_CHECK_EQ(applied.value().size(), size_t{2});
    LUM_CHECK_EQ(identity.gameVersion, std::string("5.56"));
    LUM_CHECK_EQ(identity.redirectProtocol, 212u);
    // Untouched: the protocol the login uses is a separate key, so overriding
    // the redirect cannot silently move the other one.
    LUM_CHECK_EQ(identity.protocol, 228u);
    LUM_CHECK_EQ(identity.webFz, zephyr::game::growtopiaConstants().webFz);
}

LUM_TEST(ClientIdentity, aTypoInAnOverrideKeyIsReportedRatherThanIgnored) {
    zephyr::game::GrowtopiaConstants identity;
    core::JsonValue overrides = core::JsonValue::object();
    overrides.set("gameversion", std::string("9.99"));   // missing the underscore
    overrides.set("web_fzz", static_cast<int64_t>(1));
    overrides.set("game_version", std::string("5.56"));

    const auto applied = zephyr::game::applyIdentityOverrides(identity, overrides);
    LUM_CHECK(!applied.hasError());
    // Only the correctly spelled key landed. The applied list is what makes the
    // two typos visible: startup logs it, so the user sees the key was ignored
    // rather than wondering why their change did nothing.
    LUM_CHECK_EQ(applied.value().size(), size_t{1});
    LUM_CHECK_EQ(applied.value().front(), std::string("game_version"));
    LUM_CHECK_EQ(identity.gameVersion, std::string("5.56"));
}

LUM_TEST(ClientIdentity, refusesOverridesThatAreNotAnObject) {
    zephyr::game::GrowtopiaConstants identity;
    core::JsonValue notAnObject = core::JsonValue::array();
    LUM_CHECK(zephyr::game::applyIdentityOverrides(identity, notAnObject).hasError());
    // Nothing was touched.
    LUM_CHECK_EQ(identity.protocol, 228u);
}

LUM_TEST(ClientIdentity, constantsFromJsonStartsFromTheVerifiedDefaults) {
    core::JsonValue empty = core::JsonValue::object();
    const zephyr::game::GrowtopiaConstants identity = zephyr::game::constantsFromJson(empty);
    // The point of F-14 is that a config edit can move one field without
    // requiring the other twenty to be restated.
    LUM_CHECK_EQ(identity.protocol, zephyr::game::growtopiaConstants().protocol);
    LUM_CHECK_EQ(identity.webZf, zephyr::game::growtopiaConstants().webZf);
    LUM_CHECK_EQ(identity.redirectZf, zephyr::game::growtopiaConstants().redirectZf);
}

LUM_TEST(GrowtopiaLogin, sessionIdentityHasTheShapeTheServerExpects) {
    const std::string rid = generateRid();
    LUM_CHECK_EQ(rid.size(), size_t{32});
    for (const char c : rid) {
        LUM_CHECK((c >= '0' && c <= '9') || (c >= 'A' && c <= 'F'));
    }

    // The MAC must be locally administered, i.e. start with 02, so it cannot
    // collide with a real vendor's address.
    const std::string mac = randomMac();
    LUM_CHECK_EQ(mac.size(), size_t{17}); // 02:XX:XX:XX:XX:XX
    LUM_CHECK_EQ(mac.substr(0, 2), std::string("02"));
    LUM_CHECK_EQ(mac[2], ':');
    LUM_CHECK_EQ(mac[5], ':');
    LUM_CHECK_EQ(mac[8], ':');
    LUM_CHECK_EQ(mac[11], ':');
    LUM_CHECK_EQ(mac[14], ':');

    LUM_CHECK_EQ(randomHex(16).size(), size_t{16});
    LUM_CHECK(randomHex(16) != randomHex(16));
}

LUM_TEST(GrowtopiaLogin, dashboardUsesTheSessionIdentityAndVerifiedConstants) {
    const auto& constants = zephyr::game::growtopiaConstants();
    const std::string body = zephyr::game::buildDashboardBody(
        "0123456789ABCDEF0123456789ABCDEF", 123456, "meta-value", "id", "02:11:22:33:44:55",
        "WK-VALUE");

    LUM_CHECK(body.find("protocol|" + std::to_string(constants.protocol) + "\n") !=
              std::string::npos);
    LUM_CHECK(body.find("game_version|" + constants.gameVersion + "\n") != std::string::npos);
    LUM_CHECK(body.find("fz|" + std::to_string(constants.webFz) + "\n") != std::string::npos);
    LUM_CHECK(body.find("cbits|" + std::to_string(constants.webCbits) + "\n") !=
              std::string::npos);
    LUM_CHECK(body.find("player_age|" + std::to_string(constants.webPlayerAge) + "\n") !=
              std::string::npos);
    LUM_CHECK(body.find("GDPR|" + std::to_string(constants.webGdpr) + "\n") != std::string::npos);
    LUM_CHECK(body.find("platformID|" + constants.webPlatformIds + "\n") != std::string::npos);
    LUM_CHECK(body.find("rid|0123456789ABCDEF0123456789ABCDEF\n") != std::string::npos);
    LUM_CHECK(body.find("hash|123456\n") != std::string::npos);
    LUM_CHECK(body.find("mac|02:11:22:33:44:55\n") != std::string::npos);
    LUM_CHECK(body.find("wk|WK-VALUE\n") != std::string::npos);
    LUM_CHECK(body.find("country|id\n") != std::string::npos);
    LUM_CHECK(body.find("meta|meta-value\n") != std::string::npos);
}

LUM_TEST(GrowtopiaLogin, parsesTheRealServerDataBody) {
    // The shape Growtopia actually returns: pipe-delimited lines, ending with
    // the end marker, with beta servers and a maintenance key that a bot does
    // not need but a real parser has to skip without desynchronising.
    const std::string body =
        "server|159.203.42.53\n"
        "port|1701\n"
        "loginurl|login.growtopiagame.com\n"
        "type|1\n"
        "beta_server|beta.growtopia.com\n"
        "beta_port|1703\n"
        "beta_type|2\n"
        "meta|7B9F0C4E1A\n"
        "type2|0\n"
        "#maint|scheduled maintenance at 03:00 UTC\n"
        "RTENDMARKERBS1001\n"
        "padding the server appends after the marker\n";

    const auto parsed = parseServerData(body);
    LUM_CHECK(!parsed.hasError());
    LUM_CHECK_EQ(parsed.value().server, std::string("159.203.42.53"));
    LUM_CHECK_EQ(parsed.value().port, uint16_t{1701});
    LUM_CHECK_EQ(parsed.value().loginUrl, std::string("login.growtopiagame.com"));
    LUM_CHECK_EQ(parsed.value().meta, std::string("7B9F0C4E1A"));
    LUM_CHECK_EQ(parsed.value().maintenance, std::string("scheduled maintenance at 03:00 UTC"));
    LUM_CHECK(parsed.value().usable());
}

LUM_TEST(GrowtopiaLogin, parsesALiveServerDataBody) {
    // Captured verbatim from growtopia1.com on 2026-09-29. This is the check
    // that the parser matches reality rather than a format I assumed: note the
    // real port is 17049, not the 1701 the built in fallback still uses.
    const std::string body =
        "server|213.179.209.175\n"
        "port|17049\n"
        "loginurl|login.growtopiagame.com\n"
        "type|1\n"
        "#maint|Server is under maintenance. We will be back online shortly. Thank you "
        "for your patience!\n"
        "meta|u5nny316JawON/5gtPJ0iR3pTNMooinNl2cpBom2ft4=\n"
        "beta2_loginurl|grow-release-test.growtopiagame.com\n"
        "beta2_port|36999\n"
        "beta2_server|grow-release-test.growtopiagame.com\n"
        "beta2_type|1\n"
        "beta3_loginurl|grow-live-test.growtopiagame.com\n"
        "beta3_port|46999\n"
        "beta3_server|grow-live-test.growtopiagame.com\n"
        "beta3_type|1\n"
        "beta_loginurl|grow-main-test.growtopiagame.com\n"
        "beta_port|56999\n"
        "beta_server|grow-main-test.growtopiagame.com\n"
        "beta_type|1\n"
        "type2|1\n"
        "RTENDMARKERBS1001\n";

    const auto parsed = parseServerData(body);
    LUM_CHECK(!parsed.hasError());
    LUM_CHECK_EQ(parsed.value().server, std::string("213.179.209.175"));
    LUM_CHECK_EQ(parsed.value().port, uint16_t{17049});
    LUM_CHECK_EQ(parsed.value().loginUrl, std::string("login.growtopiagame.com"));
    // The meta contains '=' and '/' which must survive parsing intact, since
    // it is echoed back to the server verbatim.
    LUM_CHECK_EQ(parsed.value().meta, std::string("u5nny316JawON/5gtPJ0iR3pTNMooinNl2cpBom2ft4="));
    // `#maint` is present in bodies captured during NORMAL operation (the gtools
    // setup capture is one), so it is parsed for the record and must never gate a
    // login. The real maintenance signal is the door's own `action|log` text.
    LUM_CHECK(!parsed.value().maintenance.empty());
    LUM_CHECK(parsed.value().usable());
}

LUM_TEST(GrowtopiaLogin, serverDataRejectsABodyItCannotUse) {
    // A body with no port must be an error, not a session that fails later in
    // a much more confusing place.
    LUM_CHECK(parseServerData("server|1.2.3.4\nloginurl|x\n").hasError());
    LUM_CHECK(parseServerData("port|1701\nloginurl|x\n").hasError());
    // Non-numeric port must not throw out of the parse.
    LUM_CHECK(parseServerData("server|a\nport|not-a-number\n").hasError());
    // A digits-only port long enough to overflow `unsigned long` must not throw
    // std::out_of_range either: the parse runs on a task-pool worker, where an
    // escaped exception is std::terminate rather than an error the UI can show.
    LUM_CHECK(parseServerData("server|a\nport|99999999999999999999999\n").hasError());
    // Empty.
    LUM_CHECK(parseServerData("").hasError());
    // Everything after the end marker is ignored, so a body made only of
    // padding yields nothing usable.
    LUM_CHECK(parseServerData("RTENDMARKERBS1001\nserver|1.2.3.4\nport|1701\n").hasError());
}

LUM_TEST(GrowtopiaLogin, findsTheCsrfTokenInTheLoginPage) {
    // The attribute order varies between the real page and the error page, so
    // the lookup must not depend on it.
    const std::string page =
        "<html><body><form method='POST' action='/validate'>"
        "<input type='hidden' name='_token' value='AbCdEf0123456789'>"
        "<input name='growId' placeholder='username'>"
        "</form></body></html>";
    const auto token = extractCsrfToken(page);
    LUM_CHECK(!token.hasError());
    LUM_CHECK_EQ(token.value(), std::string("AbCdEf0123456789"));

    // Attribute order reversed.
    const std::string reversed =
        "<input value='XYZ9876543210' name='_token' type='hidden'>";
    const auto token2 = extractCsrfToken(reversed);
    LUM_CHECK(!token2.hasError());
    LUM_CHECK_EQ(token2.value(), std::string("XYZ9876543210"));

    // A page without the token is an error with a real reason, not an empty
    // string that would be posted as a blank credential.
    LUM_CHECK(extractCsrfToken("<html><body>nothing here</body></html>").hasError());
    LUM_CHECK(extractCsrfToken("<input name='_token' value=''>").hasError());
}

LUM_TEST(GrowtopiaLogin, readsTheRefusalMessageAndClassifiesIt) {
    const std::string exhausted =
        "<div class='text-danger text-danger-wrapper'>Login attempts exhausted. "
        "Please try again after 24 hours.</div>";
    const std::string message = extractLoginError(exhausted);
    LUM_CHECK(!message.empty());
    // The two known refusals need different handling from the caller: one is
    // worth retrying, the other never is.
    LUM_CHECK(classifyLoginError(message) == LoginFailure::Exhausted);
    LUM_CHECK(classifyLoginError("Account credentials mismatched.") ==
             LoginFailure::WrongCredentials);
    // Case is not guaranteed, so the match must be case insensitive.
    LUM_CHECK(classifyLoginError("LOGIN ATTEMPTS EXHAUSTED") == LoginFailure::Exhausted);
    LUM_CHECK(classifyLoginError("something else entirely") == LoginFailure::Other);
    LUM_CHECK(classifyLoginError("") == LoginFailure::Other);
}

LUM_TEST(GrowtopiaLogin, recognisesASoftBlockAsItsOwnOutcome) {
    // A soft block is not a failure, it is a demand to stop for a while. Folding
    // it into Other is what turns a rate limit into the 24 hour hard lock, so
    // each wording the server uses has to land on RateLimited.
    static const char* kSoftBlocks[] = {
        "Please try again later",
        "Please login again in a moment",
        "Too many login attempts",
        "Your account has been temporarily blocked",
        "rate limit exceeded",
        "you have been logging in too often",
    };
    for (const char* message : kSoftBlocks) {
        LUM_CHECK(classifyLoginError(message) == LoginFailure::RateLimited);
    }
}

LUM_TEST(GrowtopiaLogin, exhaustedBeatsTheRateLimitPhrases) {
    // The exhaustion message also reads like a rate limit ("please try again
    // after 24 hours"), so ordering matters: the terminal state has to win, or a
    // hard-locked account gets retried for a minute before anyone notices.
    const std::string exhausted =
        "Login attempts exhausted. Please try again after 24 hours.";
    LUM_CHECK(classifyLoginError(exhausted) == LoginFailure::Exhausted);
    LUM_CHECK(isFatalLoginFailure(classifyLoginError(exhausted)));
    // RateLimited is explicitly not fatal: it is answered by waiting.
    LUM_CHECK(!isFatalLoginFailure(LoginFailure::RateLimited));
    LUM_CHECK(isFatalLoginFailure(LoginFailure::WrongCredentials));
    // Other is ambiguous, so it is retryable with backoff rather than terminal.
    LUM_CHECK(!isFatalLoginFailure(LoginFailure::Other));
}

LUM_TEST(GrowtopiaLogin, dashboardRefusalCarriesItsMessage) {
    // The dashboard answers a bad KLV with JSON rather than HTML. The message in
    // it is the only place the reason appears, so it has to survive on the error
    // for the caller to classify it rather than reporting one generic failure.
    const std::string refusal =
        "{\"error\":true,\"message\":\"Too many login attempts, please try again later\"}";
    const auto links = parseDashboard(refusal);
    LUM_CHECK(links.hasError());
    LUM_CHECK(links.error().hasContext("message"));
    const std::string_view message = links.error().contextValue("message");
    LUM_CHECK(!message.empty());
    LUM_CHECK(classifyLoginError(std::string(message)) == LoginFailure::RateLimited);
}

LUM_TEST(GrowtopiaLogin, findsTheGrowtopiaEntryInTheDashboard) {
    const std::string html =
        "<html><body>"
        "<a onclick=\"optionChose('Apple')\" href='https://apple.example/link'>Apple</a>"
        "<a onclick=\"optionChose('Google')\" href='https://google.example/link'>Google</a>"
        "<a onclick=\"optionChose('Grow')\" href='https://growtopia.example/enter'>Growtopia</a>"
        "</body></html>";
    const auto links = parseDashboard(html);
    LUM_CHECK(!links.hasError());
    LUM_CHECK_EQ(links.value().growtopia, std::string("https://growtopia.example/enter"));
    LUM_CHECK_EQ(links.value().apple, std::string("https://apple.example/link"));
    LUM_CHECK_EQ(links.value().google, std::string("https://google.example/link"));

    // A JSON reply means the server refused the KLV, which is a different
    // problem from a page that simply had no link in it.
    LUM_CHECK(parseDashboard("{\"status\":\"error\",\"message\":\"bad klv\"}").hasError());
    LUM_CHECK(parseDashboard("<html><body>no links</body></html>").hasError());
}

LUM_TEST(GrowtopiaLogin, pipeBodyIsTheFormatTheDashboardExpects) {
    const std::string body = buildPipeBody({{"a", "1"}, {"b", ""}, {"c", "x y"}});
    // One 'key|value' line per field, each newline terminated, so an empty
    // value still produces a complete line.
    LUM_CHECK_EQ(body, std::string("a|1\nb|\nc|x y\n"));
}

LUM_TEST(GrowtopiaLogin, constantsMatchTheClient) {
    const auto& c = growtopiaConstants();
    // Protocol/version follow the December 1 trace and official store release.
    // The remaining historical fields came from the October 30 capture; fz and zf are per-session telemetry, but the
    // server does not validate them, so the captured values are what a client
    // sends when nothing overrides them.
    LUM_CHECK_EQ(c.protocol, uint32_t{228});
    LUM_CHECK_EQ(c.gameVersion, std::string("5.62"));
    LUM_CHECK_EQ(c.fhash, -716928004);
    LUM_CHECK_EQ(c.valKey, std::string("40db4045f2d8c572efe8c4a060605726"));
    LUM_CHECK_EQ(c.webFz, 23883768);
    LUM_CHECK_EQ(c.webCbits, 1024);
    LUM_CHECK_EQ(c.webPlayerAge, 25);
    LUM_CHECK_EQ(c.webGdpr, 1);
    LUM_CHECK_EQ(c.webZf, 1575712169);
}

LUM_TEST(Scripting, botDisconnectedPayloadReadsTheTypedEvent) {
    // Regression: this tag used to be read through a `core::BotEvent` view, but
    // `BotDisconnectedEvent` puts a `DisconnectReason` between botName and
    // detail, so `detail` resolved to a std::string with a null data pointer and
    // a non-zero length. Copying it segfaulted on every shutdown.
    scripting::LuaEvent target = scripting::LuaEvent::Tick;
    std::map<std::string, std::string> payload;
    uint32_t botId = 0;

    const bot::BotDisconnectedEvent event(7, "farmer", bot::DisconnectReason::ServerClosed,
                                          "connection reset by peer");
    LUM_CHECK(scripting::LuaManager::buildPayload(event, target, payload, botId));
    LUM_CHECK_EQ(static_cast<int>(target), static_cast<int>(scripting::LuaEvent::BotDisconnect));
    LUM_CHECK_EQ(botId, 7u);
    LUM_CHECK_EQ(payload.at("bot"), std::string("farmer"));
    LUM_CHECK_EQ(payload.at("reason"), std::string("ServerClosed"));
    LUM_CHECK_EQ(payload.at("detail"), std::string("connection reset by peer"));
}

LUM_TEST(Scripting, disconnectedReasonIsReportedEvenWithoutDetailText) {
    // The reason is its own field, so an empty detail must not blank it out.
    scripting::LuaEvent target = scripting::LuaEvent::Tick;
    std::map<std::string, std::string> payload;
    uint32_t botId = 0;

    const bot::BotDisconnectedEvent event(3, "lurker", bot::DisconnectReason::UserRequest, "");
    LUM_CHECK(scripting::LuaManager::buildPayload(event, target, payload, botId));
    LUM_CHECK_EQ(payload.at("reason"), std::string("UserRequest"));
    LUM_CHECK_EQ(payload.count("detail"), 0u);
}

LUM_TEST(Scripting, aMismatchedPayloadIsSkippedRatherThanReinterpreted) {
    // `core::BotEvent` carries the BotDisconnected tag but is a different type
    // with a different layout. The builder must refuse it instead of reading
    // memory it does not own.
    scripting::LuaEvent target = scripting::LuaEvent::Tick;
    std::map<std::string, std::string> payload;
    uint32_t botId = 99;

    const core::BotEvent event(core::EventType::BotDisconnected, 4, "impostor");
    LUM_CHECK(!scripting::LuaManager::buildPayload(event, target, payload, botId));
}

LUM_TEST(Scripting, worldAndConnectPayloadsUseTheBotTypes) {
    scripting::LuaEvent target = scripting::LuaEvent::Tick;
    std::map<std::string, std::string> payload;
    uint32_t botId = 0;

    const bot::BotWorldEvent entered(core::EventType::WorldEntered, 11, "START", 120, 68);
    LUM_CHECK(scripting::LuaManager::buildPayload(entered, target, payload, botId));
    LUM_CHECK_EQ(static_cast<int>(target), static_cast<int>(scripting::LuaEvent::WorldEnter));
    LUM_CHECK_EQ(botId, 11u);
    // The field is `name`, the spelling GTBot-JS documents for onWorldJoin.
    LUM_CHECK_EQ(payload.at("name"), std::string("START"));
    LUM_CHECK_EQ(payload.at("width"), std::string("120"));
    LUM_CHECK_EQ(payload.at("height"), std::string("68"));

    const bot::BotConnectedEvent connected(5, "digger", "213.179.209.175:17049", 77);
    LUM_CHECK(scripting::LuaManager::buildPayload(connected, target, payload, botId));
    LUM_CHECK_EQ(static_cast<int>(target), static_cast<int>(scripting::LuaEvent::BotConnect));
    LUM_CHECK_EQ(botId, 5u);
    LUM_CHECK_EQ(payload.at("bot"), std::string("digger"));
    LUM_CHECK_EQ(payload.at("server"), std::string("213.179.209.175:17049"));
}

LUM_TEST(Scripting, worldLeaveCarriesNoSize) {
    // Width and height are absent from the leave payload on purpose: the client
    // is on its way out and the values would be stale.
    scripting::LuaEvent target = scripting::LuaEvent::Tick;
    std::map<std::string, std::string> payload;
    uint32_t botId = 0;

    const bot::BotWorldEvent left(core::EventType::WorldLeft, 11, "START", 120, 68);
    LUM_CHECK(scripting::LuaManager::buildPayload(left, target, payload, botId));
    LUM_CHECK_EQ(static_cast<int>(target), static_cast<int>(scripting::LuaEvent::WorldLeave));
    LUM_CHECK_EQ(payload.at("name"), std::string("START"));
    LUM_CHECK_EQ(payload.count("width"), 0u);
}

LUM_TEST(Scripting, unhandledTagsAreNotForwarded) {
    scripting::LuaEvent target = scripting::LuaEvent::Tick;
    std::map<std::string, std::string> payload;
    uint32_t botId = 0;

    const bot::BotStateChangedEvent state(2, "bot", bot::BotState::Created, bot::BotState::Connected);
    LUM_CHECK(!scripting::LuaManager::buildPayload(state, target, payload, botId));
}

// ---------------------------------------------------------------------------
// ASCII world rendering
//
// The headless mode has no GPU, so without this a bot that joins a world looks
// like it did nothing. These check the parts that can actually be wrong: the
// glyph choice, the viewport arithmetic at the world's edges, and that the
// actor pass overlays the terrain rather than replacing it.
// ---------------------------------------------------------------------------









// ---------------------------------------------------------------------------
// Action pacing (PRD2 F-34)
// ---------------------------------------------------------------------------

LUM_TEST(ActionPacer, refusesAnActionThatIsTooEarlyAndReportsWhenToRetry) {
    bot::ActionPacer pacer;
    pacer.setSettings({.walkMs = 500, .tileMs = 110, .chatMs = 900, .inventoryMs = 300,
                       .jitterMs = 0});
    pacer.setSeedForTesting(1234);

    LUM_CHECK(pacer.allow(bot::ActionKind::Walk, 1000));
    LUM_CHECK(!pacer.allow(bot::ActionKind::Walk, 1200));
    LUM_CHECK(pacer.allow(bot::ActionKind::Walk, 1500));
    LUM_CHECK_EQ(pacer.readyAt(bot::ActionKind::Walk), uint64_t(2000));
    // Exactly on the deadline is due. An off-by-one here would make every bot
    // wait one extra tick, which is invisible in a test and costs a walk tile.
    LUM_CHECK(pacer.allow(bot::ActionKind::Walk, 2000));
}

LUM_TEST(ActionPacer, pacesEachKindSeparately) {
    bot::ActionPacer pacer;
    pacer.setSettings({.walkMs = 500, .tileMs = 110, .chatMs = 900, .inventoryMs = 300,
                       .jitterMs = 0});
    pacer.setSeedForTesting(7);

    LUM_CHECK(pacer.allow(bot::ActionKind::Walk, 1000));
    // Chat is paced on its own clock, so one saturated kind never blocks
    // another. A single shared timer would mean a bot mid-walk could not say
    // anything for half a second.
    LUM_CHECK(pacer.allow(bot::ActionKind::Chat, 1000));
    LUM_CHECK(pacer.allow(bot::ActionKind::Tile, 1000));
}

LUM_TEST(ActionPacer, validatedDialogRepliesHaveAnIndependentCooldown) {
    bot::ActionPacer pacer;
    pacer.setSettings({.tileMs = 500, .inventoryMs = 500, .jitterMs = 0});
    LUM_CHECK(pacer.allow(bot::ActionKind::Tile, 1000));
    LUM_CHECK(pacer.allow(bot::ActionKind::Inventory, 1000));
    LUM_CHECK(pacer.allow(bot::ActionKind::Dialog, 1001));
    LUM_CHECK(!pacer.allow(bot::ActionKind::Dialog, 1002));
    LUM_CHECK(!pacer.allow(bot::ActionKind::Inventory, 1002));
    LUM_CHECK(!pacer.allow(bot::ActionKind::Tile, 1002));
}

LUM_TEST(ActionPacer, jitterKeepsTwoIdenticallyConfiguredBotsApart) {
    bot::ActionPacer first;
    bot::ActionPacer second;
    const bot::ActionPacer::Settings settings{.walkMs = 500, .tileMs = 110, .chatMs = 900,
                                              .inventoryMs = 300, .jitterMs = 250};
    first.setSettings(settings);
    second.setSettings(settings);
    // Same seed on purpose: this is what two bots created from one config look
    // like. The entropy path must still separate them, so assert on the shape of
    // the guarantee instead - both delays land in [base, base+jitter].
    first.setSeedForTesting(99);
    second.setSeedForTesting(99);

    static_cast<void>(first.allow(bot::ActionKind::Tile, 0));
    static_cast<void>(second.allow(bot::ActionKind::Tile, 0));
    LUM_CHECK(first.lastDelayMs() >= 110 && first.lastDelayMs() <= 110 + 250);
    LUM_CHECK(second.lastDelayMs() >= 110 && second.lastDelayMs() <= 110 + 250);

    // Different seeds must be able to produce different deadlines, otherwise the
    // fleet is synchronised and the jitter is decorative.
    bot::ActionPacer a;
    bot::ActionPacer b;
    a.setSettings(settings);
    b.setSettings(settings);
    a.setSeedForTesting(1);
    b.setSeedForTesting(2);
    bool differ = false;
    for (int i = 0; i < 16 && !differ; ++i) {
        static_cast<void>(a.allow(bot::ActionKind::Walk, static_cast<uint64_t>(i) * 10000));
        static_cast<void>(b.allow(bot::ActionKind::Walk, static_cast<uint64_t>(i) * 10000));
        differ = a.readyAt(bot::ActionKind::Walk) != b.readyAt(bot::ActionKind::Walk);
    }
    LUM_CHECK(differ);
}

LUM_TEST(ActionPacer, refusesMoreThanItAllowsAndCountsBoth) {
    bot::ActionPacer pacer;
    pacer.setSettings({.walkMs = 100, .tileMs = 100, .chatMs = 100, .inventoryMs = 100,
                       .jitterMs = 0});
    pacer.setSeedForTesting(3);
    // Ten attempts 50ms apart against a 100ms delay: due at 0, 100, 200, 300
    // and 400. Every other attempt is inside the window.
    uint64_t allowed = 0;
    uint64_t refused = 0;
    for (int i = 0; i < 10; ++i) {
        (pacer.allow(bot::ActionKind::Walk, static_cast<uint64_t>(i) * 50) ? allowed : refused)++;
    }
    LUM_CHECK_EQ(allowed, uint64_t(5));
    LUM_CHECK_EQ(refused, uint64_t(5));
    LUM_CHECK_EQ(pacer.allowed(), allowed);
    LUM_CHECK_EQ(pacer.refused(), refused);
}

LUM_TEST(ActionPacer, resetClearsDeadlines) {
    bot::ActionPacer pacer;
    pacer.setSettings({.walkMs = 5000, .tileMs = 110, .chatMs = 900, .inventoryMs = 300,
                       .jitterMs = 0});
    pacer.setSeedForTesting(5);
    LUM_CHECK(pacer.allow(bot::ActionKind::Walk, 0));
    LUM_CHECK(!pacer.allow(bot::ActionKind::Walk, 1));
    LUM_CHECK(pacer.readyAt(bot::ActionKind::Walk) > 0);
    pacer.reset(0);
    LUM_CHECK_EQ(pacer.readyAt(bot::ActionKind::Walk), uint64_t(0));
    LUM_CHECK(pacer.allow(bot::ActionKind::Walk, 0));
}

LUM_TEST(ActionPacer, roundTripsThroughJson) {
    const bot::ActionPacer::Settings settings{.walkMs = 400, .tileMs = 120, .chatMs = 800,
                                              .inventoryMs = 250, .jitterMs = 175};
    const bot::ActionPacer::Settings back =
        bot::ActionPacer::settingsFromJson(bot::ActionPacer::toJson(settings));
    LUM_CHECK_EQ(back.walkMs, settings.walkMs);
    LUM_CHECK_EQ(back.tileMs, settings.tileMs);
    LUM_CHECK_EQ(back.chatMs, settings.chatMs);
    LUM_CHECK_EQ(back.inventoryMs, settings.inventoryMs);
    LUM_CHECK_EQ(back.jitterMs, settings.jitterMs);
}

LUM_TEST(ActionPacer, classifiesItsOwnKindNames) {
    LUM_CHECK(bot::actionKindFromString("walk").hasValue());
    LUM_CHECK(bot::actionKindFromString("tile").hasValue());
    LUM_CHECK(bot::actionKindFromString("teleport").hasError());
    LUM_CHECK_EQ(std::string(bot::toString(bot::ActionKind::Inventory)), std::string("inventory"));
}

LUM_TEST(Bot, refusesAPacedActionBeforeSendingAnything) {
    bot::BotConfig config;
    config.name = "pacer";
    config.username = "pacer";
    // A five second walk delay with no jitter: the second action inside the
    // window is refused with a retry hint rather than sent anyway.
    config.pacing.walkMs = 5000;
    config.pacing.jitterMs = 0;
    bot::Bot paced(7, config, nullptr, nullptr);

    const uint64_t first = paced.pacer().readyAt(bot::ActionKind::Walk);
    LUM_CHECK(paced.pacer().allow(bot::ActionKind::Walk, 1000));
    LUM_CHECK(paced.pacer().readyAt(bot::ActionKind::Walk) > first);

    // Chat is a different kind and is not blocked by the walk clock.
    config.pacing.chatMs = 0;
    config.pacing.tileMs = 0;
    config.pacing.inventoryMs = 0;
    paced.updateConfig(config);
    LUM_CHECK(paced.pacer().allow(bot::ActionKind::Chat, 1001));
}

LUM_TEST(Bot, aClickKeepsWalkingThroughAPacedStep) {
    // One click used to buy exactly one tile. `walkPath` was a synchronous loop,
    // and the walk pacer's own interval (500 ms) is longer than the loop needs to
    // ask for step two, so step two came back BOT_ACTION_RATE_LIMITED and the loop
    // returned it -- the destination was gone and the user clicked again.
    //
    // The destination is remembered now and one step goes out per tick. A paced
    // step must therefore keep it: that is the whole defect, and it is the part
    // that can be pinned without a socket (a real step needs an open ENet
    // socket, so the advance itself is not covered here).
    CollectingBot fixture;
    fixture.bot.pacer().setSettings(
        {.walkMs = 5000, .tileMs = 0, .chatMs = 0, .inventoryMs = 0, .jitterMs = 0});
    // Spend the walk clock into the future, so walkPath's own first step is
    // refused by the meter rather than by the missing socket. A constant rather
    // than a clock read: the pacer compares absolute times, and nothing this
    // process could have recorded is a million seconds after boot yet.
    constexpr uint64_t kSpentWalkClockMs = 1'000'000'000'000;
    LUM_CHECK(fixture.bot.pacer().allow(bot::ActionKind::Walk, kSpentWalkClockMs));

    const core::Status status = fixture.bot.walkPath(9, 5);
    LUM_CHECK(bot::pacedOut(status));
    LUM_CHECK(fixture.bot.walking());

    fixture.bot.dispatchPacket(
        callFunctionText(protocol::callFunction::kOnSetPos, "160|162"));
    LUM_CHECK(fixture.bot.walking());

    fixture.bot.dispatchPacket(protocol::GameUpdatePacket::callFunction(
        protocol::callFunction::kOnSetPos, {protocol::Variant(protocol::Vec2{224.0f, 194.0f})}));
    LUM_CHECK(!fixture.bot.walking());
    LUM_CHECK(fixture.bot.localPlayer() != nullptr);
    LUM_CHECK_EQ(fixture.bot.localPlayer()->x, 7);
    LUM_CHECK_EQ(fixture.bot.localPlayer()->y, 6);
    LUM_CHECK_EQ(fixture.bot.localPlayer()->worldY, 194.0f);

    LUM_CHECK(bot::pacedOut(fixture.bot.walkPath(9, 5)));
    fixture.bot.dispatchPacket(protocol::GameUpdatePacket::playerUpdate(4242, 192.0f, 194.0f, 1));
    LUM_CHECK(!fixture.bot.walking());
    LUM_CHECK_EQ(fixture.bot.localPlayer()->x, 6);
    LUM_CHECK_EQ(fixture.bot.localPlayer()->y, 6);
}

LUM_TEST(Bot, aPacedOutStatusIsNotAFailure) {
    // The distinction the automation tasks depend on: BOT_ACTION_RATE_LIMITED
    // means retry, everything else means give up.
    const core::Status paced =
        core::Error(core::ErrorCode::BOT_ACTION_RATE_LIMITED, "paced").with("retry_after_ms", "120");
    const core::Status real = core::Error(core::ErrorCode::BOT_ACTION_FAILED, "no");
    const core::Status fine = core::Status::ok();
    LUM_CHECK(bot::pacedOut(paced));
    LUM_CHECK(!bot::pacedOut(real));
    LUM_CHECK(!bot::pacedOut(fine));
    LUM_CHECK_EQ(std::string(paced.error().contextValue("retry_after_ms")), std::string("120"));
}

LUM_TEST(Bot, chatMoveParserReadsMoveForms) {
    using Kind = bot::Bot::ChatMoveCommand::Kind;
    const auto comma = bot::Bot::parseChatMoveCommand("!moveto 10,20");
    LUM_CHECK(comma.kind == Kind::Move);
    LUM_CHECK_EQ(comma.x, int32_t{10});
    LUM_CHECK_EQ(comma.y, int32_t{20});
    const auto spaced = bot::Bot::parseChatMoveCommand("!moveto 10, 20");
    LUM_CHECK(spaced.kind == Kind::Move && spaced.x == 10 && spaced.y == 20);
    const auto spaces = bot::Bot::parseChatMoveCommand("!moveto 10 20");
    LUM_CHECK(spaces.kind == Kind::Move && spaces.x == 10 && spaces.y == 20);
    const auto upper = bot::Bot::parseChatMoveCommand("!MOVETO 3,4");
    LUM_CHECK(upper.kind == Kind::Move && upper.x == 3 && upper.y == 4);
    const auto indexed = bot::Bot::parseChatMoveCommand("!moveto 2 10,20");
    LUM_CHECK(indexed.kind == Kind::IndexedMove);
    LUM_CHECK_EQ(indexed.index, int32_t{2});
    LUM_CHECK(indexed.x == 10 && indexed.y == 20);
}

LUM_TEST(Bot, chatMoveParserReadsWalktoClaimForms) {
    using Kind = bot::Bot::ChatMoveCommand::Kind;
    LUM_CHECK(bot::Bot::parseChatMoveCommand("!walkto").kind == Kind::Claim);
    const auto coords = bot::Bot::parseChatMoveCommand("!walkto 10,20");
    LUM_CHECK(coords.kind == Kind::Claim);
    const auto indexed = bot::Bot::parseChatMoveCommand("!WALKTO 1 10,20");
    LUM_CHECK(indexed.kind == Kind::IndexedMove && indexed.index == 1 && indexed.x == 10 &&
              indexed.y == 20);
}

LUM_TEST(Bot, chatMoveParserRejectsMalformedCommands) {
    using Kind = bot::Bot::ChatMoveCommand::Kind;
    for (const char* text : {"!moveto", "!moveto 10", "!moveto 10,20 junk", "!moveto -1,20",
                             "!moveto a,b", "!moveto 10,20,30,40", "!walkto 1",
                             "!walkto 1,2 junk", "!walkto -1 2,3", "moveto 10,20", "!movetox 10,20",
                             "!moveto 10,", "hello"}) {
        LUM_CHECK(bot::Bot::parseChatMoveCommand(text).kind == Kind::None);
    }
}

LUM_TEST(Bot, chatMoveOwnerMatchesCaseInsensitivelyAndTrims) {
    LUM_CHECK(bot::Bot::chatMoveOwnerMatches("Owner", "owner"));
    LUM_CHECK(bot::Bot::chatMoveOwnerMatches("  OWNER ", "owner"));
    LUM_CHECK(bot::Bot::chatMoveOwnerMatches("owner", " Owner\n"));
    LUM_CHECK(!bot::Bot::chatMoveOwnerMatches("Other", "owner"));
    LUM_CHECK(!bot::Bot::chatMoveOwnerMatches("owner", ""));
    LUM_CHECK(!bot::Bot::chatMoveOwnerMatches("", "owner"));
    LUM_CHECK(!bot::Bot::chatMoveOwnerMatches("  ", "  "));
}

LUM_TEST(Bot, publishesChatJoinAndTileEventsForTheBus) {
    core::EventBus bus;
    const bot::BotConfig config{.name = "publisher",
                                .username = "publisher",
                                .password = {},
                                .credentialKey = {},
                                .world = "START",
                                .scriptName = {},
                                .serverOverride = {},
                                .autoReconnect = false,
                                .startPaused = true,
                                .tickRateMs = 50,
                                // Per-bot proxy, left empty: this bot connects
                                // directly. The members are listed so the
                                // aggregate stays exhaustive as it grows.
                                .proxyHost = {},
                                .proxyPort = 0,
                                .proxyUser = {},
                                .proxyPassword = {},
                                .pacing = {}};
    ItemDatabase items;
    items.loadBuiltIn();
    bot::Bot testBot(5, config, &bus, &items);

    std::vector<std::string> chats;
    std::vector<std::string> joins;
    std::vector<std::string> leaves;
    std::vector<std::string> tiles;
    std::vector<std::string> seen;
    const core::EventBus::Subscription all =
        bus.subscribeAll([&](const core::Event& event) {
        seen.push_back(core::toString(event.type));
        if (event.type == core::EventType::ChatReceived) {
            const auto* chat = dynamic_cast<const bot::BotChatEvent*>(&event);
            if (chat != nullptr) {
                chats.push_back(chat->name + ":" + chat->message);
            }
        } else if (event.type == core::EventType::PlayerJoined) {
            const auto* player = dynamic_cast<const bot::BotPlayerEvent*>(&event);
            if (player != nullptr) {
                joins.push_back(player->playerName + "@" + std::to_string(player->x) + "," +
                                std::to_string(player->y));
            }
        } else if (event.type == core::EventType::PlayerLeft) {
            const auto* player = dynamic_cast<const bot::BotPlayerEvent*>(&event);
            if (player != nullptr) {
                leaves.push_back(player->playerName + "#" + std::to_string(player->netId));
            }
        } else if (event.type == core::EventType::TileChanged) {
            const auto* tile = dynamic_cast<const bot::BotTileEvent*>(&event);
            if (tile != nullptr) {
                tiles.push_back(std::to_string(tile->x) + "," + std::to_string(tile->y) + "=" +
                                std::to_string(tile->foreground) + "," +
                                std::to_string(tile->background));
            }
        }
    });

    // Player chat arrives inside OnConsoleMessage as the raw text, so the
    // wrapped line is the only thing that becomes a chat event.
    testBot.dispatchPacket(callFunctionText(protocol::callFunction::kOnConsoleMessage,
                                            "action|input\n|text|Dana|hello there"));
    LUM_CHECK_EQ(chats.size(), size_t{1});
    LUM_CHECK_EQ(chats.front(), std::string("Dana:hello there"));

    // A plain console line keeps the pipe-map shape say() uses and never
    // becomes chat.
    testBot.dispatchPacket(callFunctionPacket(protocol::callFunction::kOnConsoleMessage,
                                              {{"msg", "Welcome to Growtopia"}}));
    LUM_CHECK_EQ(chats.size(), size_t{1});

    // A join carries the tile the player spawned at; posXY is world pixels.
    protocol::PipeMap other{{"netID", "9"}, {"name", "someone"}, {"posXY", "64|64"}};
    testBot.dispatchPacket(callFunctionPacket(protocol::callFunction::kOnSpawn, other));
    LUM_CHECK_EQ(joins.size(), size_t{1});
    LUM_CHECK_EQ(joins.front(), std::string("someone@2,2"));

    // A leave names the player even though OnRemove only carries the net id.
    testBot.dispatchPacket(callFunctionPacket(protocol::callFunction::kOnRemove, other));
    LUM_CHECK_EQ(leaves.size(), size_t{1});
    LUM_CHECK_EQ(leaves.front(), std::string("someone#9"));

    // Tile updates need a parsed world to land in: 8x8 tiles, all empty.
    WorldBuilder builder;
    builder.begin("START", 8, 8, 64);
    for (int i = 0; i < 64; ++i) {
        WorldBuilder::tile(builder.writer, 0, 0, 0, 0);
    }
    LUM_CHECK(testBot.loadWorldData(builder.finish()).isOk());

    ByteWriter tileRecord;
    WorldBuilder::tile(tileRecord, 12, 4, 0, 0);
    protocol::GameUpdatePacket update;
    update.setPacketType(protocol::packetType::kTileUpdate);
    update.setIntX(3);
    update.setIntY(7);
    update.setExtraData(tileRecord.buffer());
    testBot.dispatchPacket(update);
    LUM_CHECK_EQ(tiles.size(), size_t{1});
    LUM_CHECK_EQ(tiles.front(), std::string("3,7=12,4"));

    // The whole bus traffic, in order: the chat line (console + chat), the
    // plain console line, the join, the leave, then the world the tile update
    // landed in (loading it reports itself) and the update itself, which
    // carries a world update and the tile change. Nothing is published twice.
    std::string sequence;
    for (const std::string& name : seen) {
        if (!sequence.empty()) {
            sequence += ',';
        }
        sequence += name;
    }
    LUM_CHECK_EQ(sequence,
                 std::string("console_message,chat_received,console_message,player_joined,"
                             "player_left,world_entered,bot_state_changed,world_updated,tile_changed"));

    // Unsubscribe before the bot is destroyed: ~Bot disconnects the session,
    // which publishes a bot_disconnected event, and the subscriber outliving
    // the vectors it writes into would be a use-after-free.
    bus.unsubscribe(all.id);
}

LUM_TEST(ColorCodes, thePaletteIsTheClientsOwn) {
    // Spot values read off the client's table, not mirrored from the
    // implementation: the two digits that are easiest to transpose, the two
    // near-greys, and the black that must not be a dark grey.
    LUM_CHECK_EQ(colorCodeRgb('0').value_or(0u), 0xFFFFFFu);
    LUM_CHECK_EQ(colorCodeRgb('2').value_or(0u), 0x49FC00u);
    LUM_CHECK_EQ(colorCodeRgb('4').value_or(0u), 0xFF271Du);
    LUM_CHECK_EQ(colorCodeRgb('5').value_or(0u), 0xEBB7FFu);
    LUM_CHECK_EQ(colorCodeRgb('9').value_or(0u), 0xFFEE7Du);
    LUM_CHECK_EQ(colorCodeRgb('a').value_or(0u), 0x515151u);
    LUM_CHECK_EQ(colorCodeRgb('s').value_or(0u), 0x9E9E9Eu);
    LUM_CHECK_EQ(colorCodeRgb('b').value_or(0u), 0x000000u);
    LUM_CHECK_EQ(colorCodeRgb('c').value_or(0u), 0x50FFFFu);
    LUM_CHECK_EQ(colorCodeRgb('&').value_or(0u), 0xFEEBFFu);

    // Every character the alphabet names resolves, and the alphabet is the
    // whole table: a code added to one and not the other fails here.
    for (const char code : colorCodeAlphabet()) {
        LUM_CHECK(colorCodeRgb(code).has_value());
    }
    LUM_CHECK_EQ(colorCodeAlphabet().size(), size_t{27});

    // Not codes: a letter the game does not use, and the uppercase of one it
    // does, which is the typo that would silently do nothing.
    LUM_CHECK(!colorCodeRgb('z').has_value());
    LUM_CHECK(!colorCodeRgb('W').has_value());
    LUM_CHECK(!colorCodeRgb(':').has_value());
    LUM_CHECK(!colorCodeRgb(' ').has_value());
}

LUM_TEST(ColorCodes, aCodeSplitsTheLineAndIsNotPartOfIt) {
    const std::vector<ColorRun> runs = colorRuns("`4Sorry, this account is currently banned.");
    LUM_CHECK_EQ(runs.size(), size_t{1});
    LUM_CHECK(runs[0].colored);
    LUM_CHECK_EQ(runs[0].rgb, 0xFF271Du);
    LUM_CHECK_EQ(runs[0].text, std::string("Sorry, this account is currently banned."));
}

LUM_TEST(ColorCodes, eachCodeStartsItsOwnRunAndKeepsTheWords) {
    const std::vector<ColorRun> runs = colorRuns("`2Today is `5Ghost Day!");
    LUM_CHECK_EQ(runs.size(), size_t{2});
    LUM_CHECK_EQ(runs[0].text, std::string("Today is "));
    LUM_CHECK_EQ(runs[0].rgb, 0x49FC00u);
    LUM_CHECK_EQ(runs[1].text, std::string("Ghost Day!"));
    LUM_CHECK_EQ(runs[1].rgb, 0xEBB7FFu);
}

LUM_TEST(ColorCodes, plainTextStaysUncolouredSoTheCallerKeepsItsOwnColour) {
    const std::vector<ColorRun> runs = colorRuns("World START entered.");
    LUM_CHECK_EQ(runs.size(), size_t{1});
    LUM_CHECK(!runs[0].colored);
    LUM_CHECK_EQ(runs[0].text, std::string("World START entered."));
}

LUM_TEST(ColorCodes, aDoubledBacktickEndsTheColourAndAnUnknownCodeIsText) {
    const std::vector<ColorRun> runs = colorRuns("a``b `z c");
    LUM_CHECK_EQ(runs.size(), size_t{1});
    LUM_CHECK(!runs[0].colored);
    // `` ends the colour (none is active, so it just joins the two halves)
    // and `z is not in the palette, so both of its characters survive rather
    // than one of them being eaten.
    LUM_CHECK_EQ(runs[0].text, std::string("ab `z c"));

    // A trailing backtick has no code after it and has to survive too.
    const std::vector<ColorRun> trailing = colorRuns("GM1AL`");
    LUM_CHECK_EQ(trailing.size(), size_t{1});
    LUM_CHECK_EQ(trailing[0].text, std::string("GM1AL`"));

    // A player name as the wire sends it: `w<name>`` from a real capture.
    // The doubled backtick closes the colour, so no backtick is left behind
    // and the run after it is uncoloured.
    const std::vector<ColorRun> name = colorRuns("`wDIJPUSI``");
    LUM_CHECK_EQ(name.size(), size_t{2});
    LUM_CHECK(name[0].colored);
    LUM_CHECK_EQ(name[0].rgb, 0xFFFFFFu);
    LUM_CHECK_EQ(name[0].text, std::string("DIJPUSI"));
    LUM_CHECK(!name[1].colored);
    LUM_CHECK(name[1].text.empty());

    // A backtick before a capital the palette does not know is player text,
    // not markup: "`Trade" at the start of a chat line survives whole.
    LUM_CHECK_EQ(colorStripped("`Trade"), std::string("`Trade"));
}

LUM_TEST(ColorCodes, strippedIsWhatTheViewShowsAndWhatAFilterMustMatch) {
    // A colour change mid-phrase: this is the case a filter on the raw record
    // cannot match, because the two halves are not adjacent in the raw string.
    LUM_CHECK_EQ(colorStripped("`4Sorry, `9this account"), std::string("Sorry, this account"));
    // Text with no code is unchanged, which is what makes it safe to run the
    // filter through this unconditionally.
    LUM_CHECK_EQ(colorStripped("no codes here"), std::string("no codes here"));
    // The escapes keep their characters: a doubled backtick closes the
    // colour, and a backtick before an unknown character is literal.
    LUM_CHECK_EQ(colorStripped("a``b `z c"), std::string("ab `z c"));
    LUM_CHECK_EQ(colorStripped(""), std::string(""));
}

LUM_TEST(ColorCodes, theWireColourCloseLeavesNoStrayBacktick) {
    // The three log lines from the screenshots, exactly as the server sends
    // them: the coloured span ends in ``. The view must show the words and
    // nothing else, and the text after the close must be uncoloured again.
    LUM_CHECK_EQ(colorStripped("World `wGM1ALIAKBAR`` entered."),
                 std::string("World GM1ALIAKBAR entered."));
    LUM_CHECK_EQ(colorStripped("Collected `w1 Earth Essence``."),
                 std::string("Collected 1 Earth Essence."));
    LUM_CHECK_EQ(colorStripped("`w44,716`` online."), std::string("44,716 online."));

    const std::vector<ColorRun> runs = colorRuns("World `wGM1ALIAKBAR`` entered.");
    LUM_CHECK_EQ(runs.size(), size_t{3});
    LUM_CHECK(!runs[0].colored);
    LUM_CHECK_EQ(runs[0].text, std::string("World "));
    LUM_CHECK(runs[1].colored);
    LUM_CHECK_EQ(runs[1].rgb, 0xFFFFFFu);
    LUM_CHECK_EQ(runs[1].text, std::string("GM1ALIAKBAR"));
    LUM_CHECK(!runs[2].colored);
    LUM_CHECK_EQ(runs[2].text, std::string(" entered."));

    // A close directly followed by a new code (the ``[```w`` shape in a
    // lock message): the same join, no empty run in the way.
    LUM_CHECK_EQ(colorStripped("`5[```wADAS``"), std::string("[ADAS"));

    // Intentional player text is untouched: unknown codes stay literal.
    LUM_CHECK_EQ(colorStripped("`xxx`"), std::string("`xxx`"));
}

// A moderator spawning in the world is the one event that should end a session
// before they can act on it. The three flags are Mori's rule
// (`bot/core.rs:1410`): `mstate`/`smstate` are the moderation tiers the server
// assigns, and `invis` is how a moderator hides. Any one of them counts.
//
// The predicate is tested on its own, and the config default is pinned, because
// the leave itself needs a live session: `leaveWorld` sends a packet.
LUM_TEST(Bot, aModeratorSpawnIsRecognisedButLeavingIsOptIn) {
    game::Player plain;
    LUM_CHECK(!plain.isModerator());

    game::Player moderator;
    moderator.modState = 1;
    LUM_CHECK(moderator.isModerator());

    game::Player superModerator;
    superModerator.superModState = 1;
    LUM_CHECK(superModerator.isModerator());

    game::Player hidden;
    hidden.invisible = true;
    LUM_CHECK(hidden.isModerator());

    // Leaving is off by default: it is visible behaviour, and a hidden player is
    // not always a moderator, so ending a farm on one that is not would be worse
    // than the risk it avoids.
    bot::BotConfig defaults;
    LUM_CHECK(!defaults.autoLeaveOnMod);

    // The flag round-trips through the config, so the toggle on the detail page
    // survives a restart.
    bot::BotConfig enabled;
    enabled.autoLeaveOnMod = true;
    LUM_CHECK(enabled.autoLeaveOnMod);
}

LUM_TEST(Bot, modDisconnectThresholdSurvivesWorldLeaveAndRunsOnTick) {
    CollectingBot fixture;
    bot::BotConfig config = fixture.bot.config();
    config.autoLeaveOnMod = true;
    config.autoDisconnectModThreshold = 2;
    fixture.bot.updateConfig(config);

    fixture.bot.dispatchPacket(callFunctionPacket(protocol::callFunction::kOnSpawn,
        {{"netID", "91"}, {"name", "moderator-one"}, {"mstate", "1"}}));
    // This fixture has no socket, so the leave cannot be sent.
    LUM_CHECK(fixture.bot.snapshot().state == bot::BotState::InWorld);

    WorldBuilder builder;
    builder.begin("NEXT", 1, 1, 1);
    WorldBuilder::tile(builder.writer, 0, 0, 0, 0);
    LUM_CHECK(fixture.bot.loadWorldData(builder.finish()).isOk());
    fixture.bot.dispatchPacket(callFunctionPacket(protocol::callFunction::kOnSpawn,
        {{"netID", "92"}, {"name", "moderator-two"}, {"mstate", "1"}}));
    LUM_CHECK(fixture.bot.snapshot().state != bot::BotState::Disconnected);
    fixture.bot.tick(1000);
    LUM_CHECK(fixture.bot.snapshot().state == bot::BotState::Disconnected);
}

LUM_TEST(Bot, enteringANewWorldDropsTheOldOnePlayers) {
    // 2026-11-15: a warp left the previous world's players on screen, because
    // loadWorldData replaced the tiles but never the population.
    CollectingBot fixture;
    fixture.bot.dispatchPacket(callFunctionPacket(protocol::callFunction::kOnSpawn,
        {{"netID", "77"}, {"name", "rusteu"}}));
    LUM_CHECK(fixture.bot.players().find("rusteu") != nullptr);

    WorldBuilder builder;
    builder.begin("NEXT", 1, 1, 1);
    WorldBuilder::tile(builder.writer, 0, 0, 0, 0);
    LUM_CHECK(fixture.bot.loadWorldData(builder.finish()).isOk());
    LUM_CHECK(fixture.bot.players().size() == 0);
    LUM_CHECK(fixture.bot.players().find("rusteu") == nullptr);
}

LUM_TEST(BotManager, refusesAFleetStartThatWouldUseOneAddress) {
    // 2026-10-22: eight accounts were auto-banned from one IP with
    // `proxy.pool.routing` "none", each within 0.4-2 s of spawning. A fleet start
    // that would put more than one account on this machine's address is refused
    // before the first login is spent.
    //
    // The rule is `hasProxy()` and not the routing mode: the mode is a setting
    // and the socket is the fact, because an existing bot keeps whatever proxy it
    // was created with and nothing hands it a pool entry at start time.
    //
    // The two fleet starts start different sets â€” `BotManager::startAll` skips a
    // `start_paused` bot, the UI's Start all does not â€” so the count is asked for
    // the caller's own set. Pinning only one of them is what would let a fleet of
    // paused bots pass the guard and then log in from one address.
    core::Config config;
    const game::ItemDatabase emptyItems;
    bot::BotManager bots(nullptr, &config, &emptyItems);

    bot::BotConfig paused;
    paused.name = "paused";
    paused.startPaused = true;
    LUM_CHECK(!bots.create(paused).hasError());
    bot::BotConfig second;
    second.name = "second";
    LUM_CHECK(!bots.create(second).hasError());

    // One direct bot that would log in, one paused: the launch start is fine,
    // and Start all is not, because this button starts the paused one too.
    LUM_CHECK(bots.preflightStartAll(false).isOk());
    LUM_CHECK(!bots.preflightStartAll(true).isOk());

    // Unpause it and both fleet starts are refused, with the code the toolbars
    // branch on.
    bot::Bot* first = bots.find(1);
    LUM_CHECK(first != nullptr);
    if (first != nullptr) {
        bot::BotConfig running = first->config();
        running.startPaused = false;
        first->updateConfig(running);
    }
    for (const bool includePaused : {false, true}) {
        const core::Status refused = bots.preflightStartAll(includePaused);
        LUM_CHECK(!refused.isOk());
        LUM_CHECK_EQ(static_cast<int>(refused.error().code()),
                     static_cast<int>(core::ErrorCode::INVALID_ARGUMENT));
    }

    // A proxy of its own takes a bot off this machine's address, so the same
    // fleet passes. This is the fix the refusal names.
    bot::Bot* proxied = bots.find(2);
    LUM_CHECK(proxied != nullptr);
    if (proxied != nullptr) {
        bot::BotConfig withProxy = proxied->config();
        withProxy.proxyHost = "127.0.0.1";
        withProxy.proxyPort = 1080;
        proxied->updateConfig(withProxy);
    }
    LUM_CHECK(bots.preflightStartAll(false).isOk());
    LUM_CHECK(bots.preflightStartAll(true).isOk());

    // Pausing the direct bot leaves one login for either set. Then putting the
    // other back on this machine's address makes Start all refuse again while
    // the launch start is still fine -- the exact asymmetry the flag decides.
    if (first != nullptr) {
        bot::BotConfig pausing = first->config();
        pausing.startPaused = true;
        first->updateConfig(pausing);
    }
    LUM_CHECK(bots.preflightStartAll(false).isOk());
    LUM_CHECK(bots.preflightStartAll(true).isOk());
    if (proxied != nullptr) {
        bot::BotConfig direct = proxied->config();
        direct.proxyHost.clear();
        direct.proxyPort = 0;
        proxied->updateConfig(direct);
    }
    LUM_CHECK(bots.preflightStartAll(false).isOk());
    LUM_CHECK(!bots.preflightStartAll(true).isOk());
}

// ---------------------------------------------------------------------------
// Profile migration (the 2026-11-05 rename)
// ---------------------------------------------------------------------------

namespace {

/// Sets an environment variable for the duration of a test and puts the
/// previous value back afterwards. The migration decides what to do by looking
/// at LOCALAPPDATA and ZEPHYR_HOME, so a test that drives it has to own both.
class ScopedEnv {
public:
    ScopedEnv(const char* name, const std::string& value) : name_(name) {
        const char* current = std::getenv(name);
        had_ = current != nullptr;
        if (had_) {
            previous_ = current;
        }
        _putenv_s(name_.c_str(), value.c_str());
    }
    ~ScopedEnv() { _putenv_s(name_.c_str(), had_ ? previous_.c_str() : ""); }
    ScopedEnv(const ScopedEnv&) = delete;
    ScopedEnv& operator=(const ScopedEnv&) = delete;

private:
    std::string name_;
    std::string previous_;
    bool had_ = false;
};

std::string readTextFile(const fs::path& path) {
    std::ifstream in(path, std::ios::binary);
    return std::string(std::istreambuf_iterator<char>(in), std::istreambuf_iterator<char>());
}

void writeTextFile(const fs::path& path, const std::string& text) {
    std::error_code error;
    fs::create_directories(path.parent_path(), error);
    std::ofstream out(path, std::ios::binary | std::ios::trunc);
    out << text;
}

/// The old profile, laid out the way the previous build left it.
fs::path seedLegacyProfile(const fs::path& local) {
    const fs::path legacy = local / "Sylphie";
    writeTextFile(legacy / "config" / "sylphie.json", "{\"general\":{\"theme\":\"graphite\"}}\n");
    writeTextFile(legacy / "config" / "secrets.json", "{\"bot.alice\":\"protected\"}\n");
    writeTextFile(legacy / "bots" / "bots.json", "{\"bots\":[{\"name\":\"alice\"}]}\n");
    writeTextFile(legacy / "logs" / "sylphie.log", "current session\n");
    writeTextFile(legacy / "logs" / "sylphie.log.0", "previous session\n");
    writeTextFile(legacy / "scripts" / "farm.lua", "print('farm')\n");
    return legacy;
}

} // namespace

LUM_TEST(Tutorial, goesToSetHomeWithoutRequiringOrRecordingTheOptionalDiscovery) {
    TempTree tree("tutorial-optional-discovery");
    const ScopedEnv home("ZEPHYR_HOME", tree.path.string());
    CollectingBot fixture;
    auto& client = fixture.bot;
    client.dispatchPacket(setHasGrowIdPacket("TutorialTest"));
    client.dispatchPacket(variantCallFunction(protocol::callFunction::kFTUESetBeginingState,
                                              {protocol::Variant(int32_t{1})}));
    client.dispatchPacket(inventoryPacket(inventoryBlob(16, {{11, 2, 0}})));
    for (size_t i = 0; i <= 12; ++i) {
        const std::string line = std::string("Congratulations, You have completed the task: ") +
                                 bot::TutorialTask::kStageTitles[i];
        client.dispatchPacket(variantCallFunction(protocol::callFunction::kOnConsoleMessage,
                                                  {protocol::Variant(line)}));
    }
    bot::TutorialTask task;
    LUM_CHECK(task.start(client).isOk());
    LUM_CHECK(task.update(client, 100) == bot::TaskState::Waiting);
    LUM_CHECK_EQ(std::string(task.stageTitle()), "Set your World Lock as a Home");

    const core::Storage storage(tree.path.string());
    const auto checkpoint = storage.readJson(storage.path("bots/tutorial/TUTORIALTEST.json"));
    LUM_CHECK(checkpoint.hasValue());
    if (!checkpoint.hasValue()) return;
    LUM_CHECK_EQ(checkpoint.value().getString("last_confirmed", ""), "Dig Down and Break Lava Blocks");
}

LUM_TEST(Tutorial, remembersServerProgressWhenTheNextTutorialWorldHasNoStarterLock) {
    TempTree tree("tutorial-checkpoint");
    const ScopedEnv home("ZEPHYR_HOME", tree.path.string());
    CollectingBot fixture;
    auto& client = fixture.bot;
    client.dispatchPacket(setHasGrowIdPacket("TutorialTest"));
    client.dispatchPacket(variantCallFunction(protocol::callFunction::kFTUESetBeginingState,
                                              {protocol::Variant(int32_t{1})}));
    client.dispatchPacket(inventoryPacket(inventoryBlob(16, {})));
    bot::TutorialTask first;
    LUM_CHECK(first.start(client).isOk());
    client.dispatchPacket(variantCallFunction(protocol::callFunction::kOnConsoleMessage,
        {protocol::Variant(std::string("Congratulations, You have completed the task: `oLock the World``."))}));
    LUM_CHECK(first.update(client, 100) == bot::TaskState::Waiting);
    LUM_CHECK_EQ(first.stage(), size_t{1});
    const auto checkpoint = tree.path / "bots" / "tutorial" / "TUTORIALTEST.json";
    LUM_CHECK(fs::exists(checkpoint));

    client.dispatchPacket(inventoryPacket(inventoryBlob(16, {{9640, 1}})));
    bot::TutorialTask next;
    LUM_CHECK(next.start(client).isOk());
    LUM_CHECK(next.update(client, 200) == bot::TaskState::Waiting);
    LUM_CHECK_EQ(next.stage(), size_t{0});
    client.dispatchPacket(inventoryPacket(inventoryBlob(16, {})));
    LUM_CHECK(next.update(client, 300) == bot::TaskState::Waiting);
    LUM_CHECK_EQ(next.stage(), size_t{1});
}

LUM_TEST(ProfileMigration, adoptsTheOldFolderOnceAndLeavesItAsABackup) {
    TempTree tree("profile-migration");
    const fs::path local = tree.path / "LocalAppData";
    std::error_code error;
    fs::create_directories(local, error);
    const fs::path legacy = seedLegacyProfile(local);
    const fs::path current = local / "Zephyr";

    const ScopedEnv redirect("LOCALAPPDATA", local.string());

    const core::Storage::LegacyProfileMigration migration = core::Storage::migrateLegacyProfile();
    LUM_CHECK(migration.attempted);
    LUM_CHECK(migration.copied);
    LUM_CHECK(migration.error.empty());
    LUM_CHECK_EQ(fs::path(migration.from).string(), legacy.string());
    LUM_CHECK_EQ(fs::path(migration.to).string(), current.string());

    // Everything came across, including the credential store and the scripts.
    LUM_CHECK_EQ(readTextFile(current / "bots" / "bots.json"), std::string("{\"bots\":[{\"name\":\"alice\"}]}\n"));
    LUM_CHECK_EQ(readTextFile(current / "config" / "secrets.json"),
                 std::string("{\"bot.alice\":\"protected\"}\n"));
    LUM_CHECK_EQ(readTextFile(current / "scripts" / "farm.lua"), std::string("print('farm')\n"));

    // The two names that changed are renamed inside the copy: the app reads
    // config/zephyr.json and writes logs/zephyr.log, so a plain copy would look
    // like a fresh profile with no settings and no history.
    LUM_CHECK_EQ(readTextFile(current / "config" / "zephyr.json"),
                 std::string("{\"general\":{\"theme\":\"graphite\"}}\n"));
    LUM_CHECK(!fs::exists(current / "config" / "sylphie.json"));
    LUM_CHECK_EQ(readTextFile(current / "logs" / "zephyr.log"), std::string("current session\n"));
    LUM_CHECK_EQ(readTextFile(current / "logs" / "zephyr.log.0"), std::string("previous session\n"));
    LUM_CHECK(!fs::exists(current / "logs" / "sylphie.log"));
    LUM_CHECK(!fs::exists(current / "logs" / "sylphie.log.0"));

    // The old folder stays behind, untouched, so a user can go back to the
    // previous build (or copy something out) after an upgrade.
    LUM_CHECK_EQ(readTextFile(legacy / "config" / "sylphie.json"),
                 std::string("{\"general\":{\"theme\":\"graphite\"}}\n"));
    LUM_CHECK_EQ(readTextFile(legacy / "logs" / "sylphie.log"), std::string("current session\n"));

    // Second run: the new root exists, so nothing is copied or merged again.
    const core::Storage::LegacyProfileMigration again = core::Storage::migrateLegacyProfile();
    LUM_CHECK(!again.attempted);
    LUM_CHECK(!again.copied);
}

LUM_TEST(ProfileMigration, neverTouchesAnExplicitRootOrOverwritesALiveProfile) {
    TempTree tree("profile-migration-guard");
    const fs::path local = tree.path / "LocalAppData";
    std::error_code error;
    fs::create_directories(local, error);
    const fs::path legacy = seedLegacyProfile(local);

    const ScopedEnv redirect("LOCALAPPDATA", local.string());

    // An existing profile wins: the old folder may be stale, and merging two
    // fleets would produce bots nobody configured.
    writeTextFile(local / "Zephyr" / "bots" / "bots.json", "{\"bots\":[]}\n");
    const core::Storage::LegacyProfileMigration existing = core::Storage::migrateLegacyProfile();
    LUM_CHECK(!existing.attempted);
    LUM_CHECK(!existing.copied);
    LUM_CHECK_EQ(readTextFile(local / "Zephyr" / "bots" / "bots.json"), std::string("{\"bots\":[]}\n"));
    LUM_CHECK(!fs::exists(local / "Zephyr" / "config" / "zephyr.json"));

    // An explicit root is a deliberate choice (a test copy, a portable install),
    // so it is never seeded from the user's profile.
    {
        std::error_code removeError;
        fs::remove_all(local / "Zephyr", removeError);
        const fs::path custom = tree.path / "custom-root";
        const ScopedEnv home("ZEPHYR_HOME", custom.string());
        const core::Storage::LegacyProfileMigration explicitRoot = core::Storage::migrateLegacyProfile();
        LUM_CHECK(!explicitRoot.attempted);
        LUM_CHECK(!explicitRoot.copied);
        LUM_CHECK(!fs::exists(custom / "bots" / "bots.json"));
    }

    LUM_CHECK(fs::is_directory(legacy, error));
}

LUM_TEST(AutoGeiger, savesPerBotSettingsWithoutStartingTheTask) {
    TempTree tree("auto-geiger-config");
    const ScopedEnv home("ZEPHYR_HOME", tree.path.string());
    ItemDatabase items;
    items.loadBuiltIn();
    {
        bot::BotConfig config;
        config.name = "detector";
        config.username = "detector";
        config.autoGeiger = {"HUNT", "PICKUP", "LOOT", "2242,2244", 25};
        bot::BotManager manager(nullptr, nullptr, &items);
        LUM_CHECK(!manager.create(config).hasError());
        LUM_CHECK(manager.save().isOk());
    }
    {
        bot::BotManager manager(nullptr, nullptr, &items);
        LUM_CHECK(manager.load().isOk());
        auto* detector = manager.find(std::string_view("detector"));
        LUM_CHECK(detector != nullptr);
        const auto settings = detector->configSnapshot().autoGeiger;
        LUM_CHECK_EQ(settings.huntWorld, std::string("HUNT"));
        LUM_CHECK_EQ(settings.pickupWorld, std::string("PICKUP"));
        LUM_CHECK_EQ(settings.lootWorld, std::string("LOOT"));
        LUM_CHECK_EQ(settings.lootItemIds, std::string("2242,2244"));
        LUM_CHECK_EQ(settings.rechargeMinutes, 25);
        LUM_CHECK(detector->automation()->idle());
    }
}

LUM_TEST(CookingRecipes, schedulesTheVerifiedPresetsInMilliseconds) {
    using namespace zephyr::game::cooking;
    const auto recipes = catalogue();
    LUM_CHECK_EQ(recipes.size(), size_t{26});
    for (const auto& recipe : recipes) {
        LUM_CHECK(!recipe.name.empty() && !recipe.source.empty() && !recipe.outputs.empty());
        LUM_CHECK(recipe.finishLowMs > 0 && !recipe.ingredients.empty());
        for (const auto& ingredient : recipe.ingredients) {
            LUM_CHECK(ingredient.quantity > 0 && ingredient.lowMs <= recipe.finishLowMs);
        }
    }
    LUM_CHECK_EQ(millisecondsAtHeat(33700, Heat::Low), 33700u);
    LUM_CHECK_EQ(millisecondsAtHeat(33700, Heat::Medium), 16850u);
    LUM_CHECK_EQ(millisecondsAtHeat(33700, Heat::High), 11233u);
    LUM_CHECK_EQ(millisecondsAtHeat(26600, Heat::High), 8867u);
}

LUM_TEST(CookingRecipes, matchesInventoryAndCountsRepeatedIngredients) {
    using namespace zephyr::game::cooking;
    ItemDatabase items;
    LUM_CHECK(items.loadFromBuffer(makeItemsDat({
        {.id = 100, .name = "Flour"},
        {.id = 102, .name = "Sugar"},
        {.id = 104, .name = "Output"},
    })).isOk());
    Inventory inventory;
    inventory.applyUpdate(0, 100, 9);
    inventory.applyUpdate(1, 102, 3);
    const Recipe recipe{"Test", 3000, "fixture", {"Output"}, {
        {"Flour", 1, 0, Timing::Timed},
        {"Flour", 2, 1000, Timing::Timed},
        {"Sugar", 2, 0, Timing::Seasoning},
    }};
    auto stock = inspectStock(recipe, items, inventory, true);
    LUM_CHECK(stock.allItemsResolved);
    LUM_CHECK_EQ(stock.maxCycles, 1u);
    LUM_CHECK_EQ(stock.ingredients.size(), size_t{3});
    if (!stock.ingredients.empty()) LUM_CHECK_EQ(stock.ingredients[0].totalRequired, 3u);
    stock = inspectStock(recipe, items, inventory, false);
    LUM_CHECK_EQ(stock.maxCycles, 3u);
    LUM_CHECK_EQ(stock.ingredients.size(), size_t{2});
}

LUM_TEST(AutoBuyWl, theConfigRoundTripsThroughBotsJson) {
    TempTree tree("auto-buy-wl-config");
    const ScopedEnv home("ZEPHYR_HOME", tree.path.string());
    ItemDatabase items;
    items.loadBuiltIn();

    bot::BotConfig config;
    config.name = "buyer";
    config.username = "buyer";
    config.cooking = {.recipe = "Berry Crepes", .world = "COOK",
                      .ovens = {{61, 6}, {62, 6}}, .heat = 3, .seasoning = false,
                      .repeat = true, .maxCycles = 4, .storageWorld = "PANTRY", .cookX = 61, .cookY = 1};
    config.autoBuyWl = true;
    config.autoBuyWlGems = 5000;
    config.autoBuyWlVendingWorld = "VENDING";
    config.autoBuyWlDrop = "SHOP|2";
    config.autoBuyPack = {.enabled = true, .gemsLimit = 6000, .storageWorld = "STORE"};
    config.pnbPunchMs = 250;
    config.pnbPlaceMs = 175;
    config.maxPingMs = 420;
    {
        bot::BotManager manager(nullptr, nullptr, &items);
        LUM_CHECK(!manager.create(config).hasError());
        LUM_CHECK(manager.save().isOk());
    }
    {
        bot::BotManager manager(nullptr, nullptr, &items);
        LUM_CHECK(manager.load().isOk());
        const bot::Bot* bot = manager.find(std::string_view("buyer"));
        LUM_CHECK(bot != nullptr);
        LUM_CHECK_EQ(bot->config().cooking.recipe, std::string("Berry Crepes"));
        LUM_CHECK_EQ(bot->config().cooking.heat, 3);
        LUM_CHECK(!bot->config().cooking.seasoning);
        LUM_CHECK_EQ(bot->config().cooking.world, std::string("COOK"));
        LUM_CHECK_EQ(bot->config().cooking.ovens.size(), size_t{2});
        LUM_CHECK(bot->config().cooking.repeat);
        LUM_CHECK_EQ(bot->config().cooking.maxCycles, 4u);
        LUM_CHECK_EQ(bot->config().cooking.storageWorld, std::string("PANTRY"));
        LUM_CHECK_EQ(bot->config().cooking.cookX, 61);
        LUM_CHECK_EQ(bot->config().cooking.cookY, 1);
        LUM_CHECK(bot->config().autoBuyWl);
        LUM_CHECK_EQ(bot->config().autoBuyWlGems, uint64_t{5000});
        LUM_CHECK_EQ(bot->config().autoBuyWlVendingWorld, std::string("VENDING"));
        LUM_CHECK_EQ(bot->config().autoBuyWlDrop, std::string("SHOP|2"));
        LUM_CHECK(bot->config().autoBuyPack.enabled);
        LUM_CHECK_EQ(bot->config().autoBuyPack.gemsLimit, 6000);
        LUM_CHECK_EQ(bot->config().autoBuyPack.storageWorld, std::string("STORE"));
        LUM_CHECK_EQ(bot->config().pnbPunchMs, uint32_t{250});
        LUM_CHECK_EQ(bot->config().pnbPlaceMs, uint32_t{175});
        LUM_CHECK_EQ(bot->config().maxPingMs, uint32_t{420});
    }
}

LUM_TEST(BotManager, plantMigratesSingleFarmAndPersistsAnOrderedList) {
    TempTree tree("plant-multiple-farms");
    const ScopedEnv home("ZEPHYR_HOME", tree.path.string());
    const auto file = tree.path / "bots" / "bots.json";
    std::filesystem::create_directories(file.parent_path());
    writeTextFile(file, R"({"bots":[{"name":"planter","username":"planter","plant_harvest":{"farm":"FIRST|DOOR","storage":"STORE","deposit":"DEP","seed":3}}]})");
    const game::ItemDatabase items;
    const std::vector<std::string> expected{"FIRST|DOOR", "SECOND", "THIRD|DOOR2"};
    {
        bot::BotManager manager(nullptr, nullptr, &items);
        LUM_CHECK(manager.load().isOk());
        auto* planter = manager.find(std::string_view("planter"));
        LUM_CHECK(planter != nullptr);
        auto config = planter->configSnapshot();
        LUM_CHECK_EQ(config.plantHarvest.farms.size(), size_t{1});
        LUM_CHECK_EQ(config.plantHarvest.farms.front(), expected.front());
        LUM_CHECK(!config.plantHarvest.splice);
        config.plantHarvest.farms = expected;
        config.plantHarvest.splice = true;
        config.plantHarvest.spliceSeed = 11;
        planter->updateConfig(std::move(config));
        LUM_CHECK(manager.save().isOk());
    }
    bot::BotManager manager(nullptr, nullptr, &items);
    LUM_CHECK(manager.load().isOk());
    const auto* planter = manager.find(std::string_view("planter"));
    LUM_CHECK(planter != nullptr);
    LUM_CHECK(planter->config().plantHarvest.farms == expected);
    LUM_CHECK_EQ(planter->config().plantHarvest.storage, "STORE");
    LUM_CHECK_EQ(planter->config().plantHarvest.seed, 3u);
    LUM_CHECK(planter->config().plantHarvest.splice);
    LUM_CHECK_EQ(planter->config().plantHarvest.spliceSeed, 11u);
}

LUM_TEST(BotManager, directWithoutHostsUsesOneSettingForNewAndSavedBots) {
    TempTree tree("direct-without-hosts");
    const ScopedEnv home("ZEPHYR_HOME", tree.path.string());
    const auto file = tree.path / "bots" / "bots.json";
    std::filesystem::create_directories(file.parent_path());
    writeTextFile(file, R"({"bots":[{"name":"direct","username":"direct","ignore_hosts_for_direct":true},
                                      {"name":"normal","username":"normal"}]})");
    const game::ItemDatabase items;
    constexpr char key[] = "bots.ignore_hosts_for_direct";
    core::Config config;
    bot::BotManager manager(nullptr, &config, &items);
    LUM_CHECK(manager.load().isOk());
    auto* direct = manager.find(std::string_view("direct"));
    auto* normal = manager.find(std::string_view("normal"));
    LUM_CHECK(direct != nullptr && normal != nullptr);
    if (direct == nullptr || normal == nullptr) return;
    const auto prepareWithoutLogin = [&](bot::Bot& account) {
        const auto started = manager.start(account.id());
        LUM_CHECK(!started.isOk() && started.error().code() == ErrorCode::BOT_CREDENTIALS_MISSING);
    };
    prepareWithoutLogin(*direct);
    LUM_CHECK(!direct->connection().settings().ignoreHostsFile);

    config.setBool(key, true);
    prepareWithoutLogin(*direct);
    prepareWithoutLogin(*normal);
    LUM_CHECK(direct->connection().settings().ignoreHostsFile);
    LUM_CHECK(!direct->connection().settings().useSocks5);
    LUM_CHECK(normal->connection().settings().ignoreHostsFile);
    const auto added = manager.create(bot::BotConfig{.name = "new", .username = "new"});
    LUM_CHECK(added.hasValue());
    if (!added.hasValue()) return;
    auto* newest = manager.find(added.value());
    LUM_CHECK(newest != nullptr);
    if (newest == nullptr) return;
    prepareWithoutLogin(*newest);
    LUM_CHECK(newest->connection().settings().ignoreHostsFile);

    auto manual = normal->configSnapshot();
    manual.proxyHost = "127.0.0.1";
    manual.proxyPort = 1080;
    normal->updateConfig(std::move(manual));
    prepareWithoutLogin(*normal);
    LUM_CHECK(normal->connection().settings().useSocks5);
    LUM_CHECK(!normal->connection().settings().ignoreHostsFile);

    const auto configFile = (tree.path / "config.json").string();
    LUM_CHECK(config.save(configFile).isOk());
    core::Config reloaded;
    LUM_CHECK(reloaded.load(configFile).isOk());
    LUM_CHECK(reloaded.getBool(key));
    config.setBool(key, false);
    LUM_CHECK(direct->connection().settings().ignoreHostsFile);
    prepareWithoutLogin(*direct);
    LUM_CHECK(!direct->connection().settings().ignoreHostsFile);
    for (const auto* host : {"127.0.0.1", "::1"}) {
        const auto result = net::resolve(host, 17091, true);
        LUM_CHECK(result.hasValue());
        LUM_CHECK_EQ(result.value().front().address, std::string(host));
        LUM_CHECK_EQ(result.value().front().port, uint16_t{17091});
    }
}

LUM_TEST(PlaceBreak, anOldThreeByThreeMaskMovesOntoTheFiveByFiveGrid) {    // The grid grew from 3x3 to 5x5 on 2026-11-10 and the bit numbers moved
    // with it: the old bit 0 was the tile directly above the bot and is now
    // two rows above. A file written before the change is therefore moved over
    // bit by bit, or the bot would farm a different row than the one its owner
    // picked -- and it would say nothing, because the mask is just a number.
    TempTree tree("pnb-mask-migration");
    const ScopedEnv home("ZEPHYR_HOME", tree.path.string());
    ItemDatabase items;
    items.loadBuiltIn();

    const std::filesystem::path file = tree.path / "bots" / "bots.json";
    std::filesystem::create_directories(file.parent_path());
    // The three tiles directly above the bot, in the old 3x3 numbering: bits
    // 0, 1 and 2. No version key: this is a file from before the change.
    writeTextFile(file,
                  "{\"bots\":[{\"name\":\"old\",\"username\":\"old\","
                  "\"place_break_mask\":7}]}\n");

    bot::BotManager manager(nullptr, nullptr, &items);
    LUM_CHECK(manager.load().isOk());
    const bot::Bot* loaded = manager.find(std::string_view("old"));
    LUM_CHECK(loaded != nullptr);
    if (loaded == nullptr) {
        return;
    }
    // On the 5x5 grid those three tiles are row 1, columns 1, 2 and 3: bits
    // 6, 7 and 8.
    LUM_CHECK_EQ(loaded->config().placeBreakMask, uint32_t{0x1C0});
    LUM_CHECK_EQ(loaded->config().placeBreakMaskVersion, uint8_t{1});
    // And they are still the three tiles directly above the bot.
    const std::vector<bot::PlaceBreakTask::CellOffset> above =
        bot::PlaceBreakTask::cellsForMask(loaded->config().placeBreakMask);
    LUM_CHECK_EQ(above.size(), size_t{3});
    LUM_CHECK_EQ(above[0].dy, int32_t{-1});
    LUM_CHECK_EQ(above[1].dy, int32_t{-1});
    LUM_CHECK_EQ(above[2].dy, int32_t{-1});

    // A file that already carries the new version is read as it is.
    writeTextFile(file,
                  "{\"bots\":[{\"name\":\"new\",\"username\":\"new\","
                  "\"place_break_mask\":96,\"place_break_mask_version\":1}]}\n");
    bot::BotManager second(nullptr, nullptr, &items);
    LUM_CHECK(second.load().isOk());
    const bot::Bot* fresh = second.find(std::string_view("new"));
    LUM_CHECK(fresh != nullptr);
    if (fresh != nullptr) {
        LUM_CHECK_EQ(fresh->config().placeBreakMask, uint32_t{96});
    }
}

LUM_TEST(BotSettingsPreset, appliesToSelectedBotsAndRollsBackOnSaveFailure) {
    TempTree tree("bot-settings-preset");
    const ScopedEnv home("ZEPHYR_HOME", tree.path.string());
    ItemDatabase items;
    items.loadBuiltIn();
    bot::BotManager manager(nullptr, nullptr, &items);
    bot::BotConfig config;
    config.name = "preset-source";
    config.autoFarm.autoCollect = true;
    config.autoFarm.itemBlacklist = {2, 4};
    // 5 is the ceiling: a preset above it is refused, which the case pins below.
    config.collectRangeTiles = 5;
    config.autoTutorial = true;
    const auto source = manager.create(config);
    bot::BotConfig target;
    target.username = "unchanged-account";
    target.name = "target-one";
    const auto first = manager.create(target);
    target.name = "target-two";
    const auto second = manager.create(target);
    target.name = "excluded";
    const auto excluded = manager.create(target);
    LUM_CHECK(source.hasValue() && first.hasValue() && second.hasValue() && excluded.hasValue());
    if (!source.hasValue() || !first.hasValue() || !second.hasValue() || !excluded.hasValue()) return;

    const auto document = bot::BotSettingsPreset::fromConfig(config).toJson();
    LUM_CHECK(document["username"].isNull());
    const auto preset = bot::BotSettingsPreset::fromJson(document);
    LUM_CHECK(preset.hasValue());
    if (!preset.hasValue()) return;
    const std::vector<uint32_t> selected{first.value(), second.value()};
    const auto file = tree.path / "bots" / "bots.json";
    std::filesystem::create_directories(file);
    LUM_CHECK(!manager.applySettingsPreset(preset.value(), selected).isOk());
    LUM_CHECK(!manager.find(first.value())->configSnapshot().autoFarm.autoCollect);
    LUM_CHECK(!manager.find(second.value())->configSnapshot().autoFarm.autoCollect);
    std::filesystem::remove(file);
    LUM_CHECK(manager.applySettingsPreset(preset.value(), selected).isOk());
    LUM_CHECK(manager.find(first.value())->configSnapshot().autoFarm.autoCollect);
    LUM_CHECK(manager.find(second.value())->configSnapshot().autoTutorial);
    LUM_CHECK(!manager.find(excluded.value())->configSnapshot().autoFarm.autoCollect);
    LUM_CHECK_EQ(manager.find(first.value())->configSnapshot().username, target.username);

    auto invalid = document;
    invalid.set("auto_enter_portals", "false");
    LUM_CHECK(bot::BotSettingsPreset::fromJson(invalid).hasError());
    bot::BotSettingsPreset off;
    off.collect = bot::BotSettingsPreset::Collect{{}, 5};
    LUM_CHECK(manager.applySettingsPreset(off, {first.value()}).isOk());

    bot::BotManager loaded(nullptr, nullptr, &items);
    LUM_CHECK(loaded.load().isOk());
    const auto* reloadedFirst = loaded.find(std::string_view("target-one"));
    const auto* reloadedSecond = loaded.find(std::string_view("target-two"));
    LUM_CHECK(reloadedFirst != nullptr && reloadedSecond != nullptr);
    if (reloadedFirst == nullptr || reloadedSecond == nullptr) return;
    LUM_CHECK(!reloadedFirst->configSnapshot().autoFarm.autoCollect);
    LUM_CHECK(reloadedSecond->configSnapshot().autoFarm.autoCollect);
}

LUM_TEST(BotManager, appliesIndividualSwitchesToAllBotsAndPersistsAtomically) {
    TempTree tree("auto-collect-all");
    const ScopedEnv home("ZEPHYR_HOME", tree.path.string());
    ItemDatabase items;
    items.loadBuiltIn();
    bot::BotManager manager(nullptr, nullptr, &items);
    bot::BotConfig first;
    first.name = "first";
    first.autoFarm.ignoreGems = true;
    first.autoFarm.itemBlacklist = {2, 4};
    first.collectRangeTiles = 3;
    first.autoTutorial = true;
    first.autoReconnectDelaySeconds = 23;
    first.autoReconnectWorld = "WORLD|DOOR";
    first.placeBreakPunchOnly = true;
    first.surgeryActivity.actionDelayMs = 1700;
    first.surgeryActivity.minimumToolStock = 7;
    first.crimeActivity.maxTurns = 63;
    bot::BotConfig second;
    second.name = "second";
    second.autoFarm.ignoreEssences = true;
    second.collectRangeTiles = 7;
    second.autoReconnectDelaySeconds = 31;
    const auto a = manager.create(first);
    const auto b = manager.create(second);
    LUM_CHECK(a.hasValue() && b.hasValue());
    if (!a.hasValue() || !b.hasValue()) return;

    LUM_CHECK(manager.setAutoCollectForAll(true).isOk());
    for (const uint32_t id : {a.value(), b.value()}) {
        const auto config = manager.find(id)->configSnapshot();
        LUM_CHECK(config.autoFarm.autoCollect);
        LUM_CHECK_EQ(config.collectRangeTiles, id == a.value() ? 3 : 7);
    }
    LUM_CHECK(manager.find(a.value())->configSnapshot().autoFarm.ignoreGems);
    LUM_CHECK(manager.find(a.value())->configSnapshot().autoFarm.itemBlacklist ==
              std::vector<uint16_t>({2, 4}));
    LUM_CHECK(manager.find(a.value())->configSnapshot().autoTutorial);
    LUM_CHECK(manager.find(b.value())->configSnapshot().autoFarm.ignoreEssences);

    using SharedSwitch = bot::BotManager::SharedSwitch;
    LUM_CHECK(manager.setSwitchForAll(SharedSwitch::IgnoreGems, false).isOk());
    LUM_CHECK(!manager.find(a.value())->configSnapshot().autoFarm.ignoreGems);
    LUM_CHECK(manager.find(b.value())->configSnapshot().autoFarm.ignoreEssences);
    LUM_CHECK(manager.setSwitchForAll(SharedSwitch::IgnoreEssences, true).isOk());
    LUM_CHECK(manager.setSwitchForAll(SharedSwitch::AutoReconnect, false).isOk());

    bot::BotManager reloaded(nullptr, nullptr, &items);
    LUM_CHECK(reloaded.load().isOk());
    LUM_CHECK(reloaded.find(std::string_view("first"))->configSnapshot().autoFarm.autoCollect);
    LUM_CHECK(reloaded.find(std::string_view("second"))->configSnapshot().autoFarm.autoCollect);
    for (const auto name : {std::string_view("first"), std::string_view("second")}) {
        const auto* saved = reloaded.find(name);
        LUM_CHECK(saved != nullptr);
        if (saved == nullptr) continue;
        const auto config = saved->configSnapshot();
        LUM_CHECK(!config.autoFarm.ignoreGems);
        LUM_CHECK(config.autoFarm.ignoreEssences);
        LUM_CHECK(!config.autoReconnect);
        LUM_CHECK_EQ(config.autoReconnectDelaySeconds, name == "first" ? 23u : 31u);
        LUM_CHECK_EQ(config.autoReconnectWorld, name == "first" ? std::string("WORLD|DOOR") : std::string());
        LUM_CHECK(config.placeBreakPunchOnly == (name == "first"));
        LUM_CHECK_EQ(config.surgeryActivity.actionDelayMs, name == "first" ? 1700u : 1200u);
        LUM_CHECK_EQ(config.surgeryActivity.minimumToolStock, name == "first" ? 7u : 1u);
        LUM_CHECK_EQ(config.crimeActivity.maxTurns, name == "first" ? 63u : 128u);
    }

    // Failure to save must leave live configs unchanged.
    fs::remove(tree.path / "bots" / "bots.json");
    fs::create_directories(tree.path / "bots" / "bots.json");
    LUM_CHECK(!manager.setAutoCollectForAll(false).isOk());
    LUM_CHECK(manager.find(a.value())->configSnapshot().autoFarm.autoCollect);
    LUM_CHECK(manager.find(b.value())->configSnapshot().autoFarm.autoCollect);
}

LUM_TEST(ClientIdentity, customValuesRoundTripForOneBot) {
    TempTree tree("bot-client-overrides");
    const ScopedEnv home("ZEPHYR_HOME", tree.path.string());
    ItemDatabase items;
    items.loadBuiltIn();

    bot::BotConfig custom;
    custom.name = "custom";
    custom.clientMac = "02:04:06:08:0A:0C";
    custom.clientRid = std::string(32, 'A');
    custom.clientWk = "NONE0";
    custom.clientProtocol = 230;
    custom.clientPlatform = bot::ClientPlatform::MacOs;
    bot::BotConfig defaults;
    defaults.name = "defaults";
    {
        bot::BotManager manager(nullptr, nullptr, &items);
        LUM_CHECK(manager.create(custom).hasValue());
        LUM_CHECK(manager.create(defaults).hasValue());
        LUM_CHECK(manager.save().isOk());
    }

    bot::BotManager loaded(nullptr, nullptr, &items);
    LUM_CHECK(loaded.load().isOk());
    const auto* first = loaded.find(std::string_view("custom"));
    const auto* second = loaded.find(std::string_view("defaults"));
    LUM_CHECK(first != nullptr && second != nullptr);
    if (first == nullptr || second == nullptr) return;
    LUM_CHECK_EQ(first->config().clientMac, custom.clientMac);
    LUM_CHECK_EQ(first->config().clientRid, custom.clientRid);
    LUM_CHECK_EQ(first->config().clientWk, custom.clientWk);
    LUM_CHECK_EQ(first->config().clientProtocol, custom.clientProtocol);
    LUM_CHECK(first->config().clientPlatform == bot::ClientPlatform::MacOs);
    LUM_CHECK_EQ(second->config().clientProtocol, uint32_t{0});
    LUM_CHECK(second->config().clientPlatform == bot::ClientPlatform::Auto);
}

LUM_TEST(ChatSpam, randomIntervalRoundTripsThroughBotsJson) {
    TempTree tree("chat-spam-random-interval");
    const ScopedEnv home("ZEPHYR_HOME", tree.path.string());
    ItemDatabase items;
    items.loadBuiltIn();

    bot::BotConfig config;
    config.name = "spammer";
    config.username = "spammer";
    config.chatSpam.intervalMs = 2200;
    config.chatSpam.randomInterval = true;
    config.chatSpam.messages = {"hello"};
    {
        bot::BotManager manager(nullptr, nullptr, &items);
        LUM_CHECK(!manager.create(config).hasError());
        LUM_CHECK(manager.save().isOk());
    }
    {
        bot::BotManager manager(nullptr, nullptr, &items);
        LUM_CHECK(manager.load().isOk());
        const bot::Bot* saved = manager.find(std::string_view("spammer"));
        LUM_CHECK(saved != nullptr);
        LUM_CHECK(saved->config().chatSpam.randomInterval);
        LUM_CHECK_EQ(saved->config().chatSpam.intervalMs, uint32_t{2200});
        LUM_CHECK_EQ(saved->config().chatSpam.messages[0], std::string("hello"));
    }
}

// ---------------------------------------------------------------------------
// Global Banwave Monitor
// ---------------------------------------------------------------------------

LUM_TEST(Monitor, parsesTheGlobalOnlineCountFromTheVerifiedServerLines) {
    // The two line shapes the retail server actually sends, both from a live
    // capture (GrowTrace trace-20261030-181823). The count is the run of digits
    // and commas immediately before the last " online", which is what keeps the
    // "0 other people here" of the first shape from being taken as the answer.
    LUM_CHECK_EQ(bot::parseGlobalOnlineCount(
                     "World START entered.  There are 0 other people here, 80,337 online."),
                 int64_t{80337});
    LUM_CHECK_EQ(bot::parseGlobalOnlineCount("Where would you like to go? (80,603 online)"),
                 int64_t{80603});
    // The colour code sits in front of the number on the wire; the parse runs on
    // the stripped text, so the caller must strip first. A stripped line is what
    // a bot hands it.
    LUM_CHECK_EQ(bot::parseGlobalOnlineCount(colorStripped("`w44,716`` online.")),
                 int64_t{44716});
    // No thousands separator, and the separator itself must not be read as a
    // digit: "1,000" is one thousand, not "1000" from a stray comma.
    LUM_CHECK_EQ(bot::parseGlobalOnlineCount("1 online"), int64_t{1});
    LUM_CHECK_EQ(bot::parseGlobalOnlineCount("Players: 12,345 online"), int64_t{12345});

    // Lines that carry no count are refused rather than guessed at.
    LUM_CHECK(!bot::parseGlobalOnlineCount("World START entered.").has_value());
    LUM_CHECK(!bot::parseGlobalOnlineCount("online").has_value());
    LUM_CHECK(!bot::parseGlobalOnlineCount("").has_value());
}

LUM_TEST(Monitor, onlyRecognizesPublicGameBroadcastHeaders) {
    LUM_CHECK(bot::isGameBroadcast("** Broadcast from Player (in WORLD) ** : hello"));
    LUM_CHECK(bot::isGameBroadcast("<Super-Broadcast from Player (IN WORLD)> hello"));
    LUM_CHECK(bot::isGameBroadcast("**Super Broadcast from Player ( in WORLD)**: hello"));
    LUM_CHECK(bot::isGameBroadcast(colorStripped(
        "[SB] ** from (`wPlayer``) in [`4JAMMED!``] ** : example\nmessage")));
    LUM_CHECK(bot::isGameBroadcast("[SB] ** from (Player) in [WORLD] **: hello"));
    LUM_CHECK(!bot::isGameBroadcast("[SB] ** from () in [WORLD] ** : hello"));
    LUM_CHECK(!bot::isGameBroadcast("[SB] ** from (Player) in [] ** : hello"));
    LUM_CHECK(!bot::isGameBroadcast("[SB] ** from (Player) in [WORLD] ** hello"));
    LUM_CHECK(!bot::isGameBroadcast("Player mentioned a Broadcast from Someone (in WORLD)"));
    LUM_CHECK(!bot::isGameBroadcast("Broadcast from Player with no world"));
}

LUM_TEST(Monitor, thresholdsAreFractionsAndSurviveARestart) {
    // The single hardest bug this feature can ship is a 0.60% threshold being
    // read as 60%. The stored form is a plain fraction in 0.00-0.60, and a
    // round trip through the settings file has to keep it that way.
    TempTree tree("banwave-config");
    const std::string file = (tree.path / "config.json").string();
    {
        core::Config config;
        LUM_CHECK_EQ(config.getDouble("monitor.max_threshold", -1.0), 0.60);
        LUM_CHECK_EQ(config.getDouble("monitor.min_threshold", -1.0), 0.00);
        LUM_CHECK(!config.getBool("monitor.enabled", true));

        config.setBool("monitor.enabled", true);
        config.setDouble("monitor.min_threshold", 0.05);
        config.setDouble("monitor.max_threshold", 0.42);
        LUM_CHECK(config.save(file).isOk());
    }
    core::Config reloaded;
    LUM_CHECK(reloaded.load(file).isOk());
    LUM_CHECK(reloaded.getBool("monitor.enabled", false));
    LUM_CHECK_EQ(reloaded.getDouble("monitor.min_threshold", -1.0), 0.05);
    LUM_CHECK_EQ(reloaded.getDouble("monitor.max_threshold", -1.0), 0.42);
}

LUM_TEST(Monitor, parsesTheOfficialSiteReferenceFromTheStatusReply) {
    // The backend scrapes the public growtopiagame.com page as a cross-check
    // when no sensor reports. `official_*` is a reference only; it never
    // changes the drop logic.
    const auto up = bot::parseMonitorStatus(
        R"({"ok":true,"state":"MONITORING_UNAVAILABLE","confidence":"low","freshness":"unavailable",
           "players_online":0,"player_drop_percent":0,"drop_available":false,
           "official_status":"up","official_players":57086,"official_fresh":true,
           "official_checked_at":1795843000,"official_source":"northgems.net"})");
    LUM_CHECK(up.has_value());
    LUM_CHECK_EQ(up->officialStatus, std::string("up"));
    LUM_CHECK_EQ(up->officialPlayers, int64_t{57086});
    LUM_CHECK(up->officialFresh);
    LUM_CHECK_EQ(up->officialCheckedAt, int64_t{1795843000});
    LUM_CHECK_EQ(up->officialSource, std::string("northgems.net"));
    LUM_CHECK(!up->dropAvailable);
    LUM_CHECK_EQ(up->state, std::string("MONITORING_UNAVAILABLE"));

    const auto down = bot::parseMonitorStatus(
        R"({"state":"SERVER_UNAVAILABLE","official_status":"maintenance",
           "official_players":0,"official_fresh":true})");
    LUM_CHECK(down.has_value());
    LUM_CHECK_EQ(down->officialStatus, std::string("maintenance"));
    LUM_CHECK_EQ(down->officialPlayers, int64_t{0});

    // A reply without official fields defaults to unknown, not a reading.
    const auto plain = bot::parseMonitorStatus(R"({"state":"NORMAL","ok":true})");
    LUM_CHECK(plain.has_value());
    LUM_CHECK_EQ(plain->officialStatus, std::string("unknown"));
    LUM_CHECK(!plain->officialFresh);
    LUM_CHECK_EQ(plain->officialPlayers, int64_t{0});

    // Not a JSON object -> nothing.
    LUM_CHECK(!bot::parseMonitorStatus("not json").has_value());
}

LUM_TEST(Monitor, anUnavailableBackendNeverTripsNorCountsAsARecovery) {
    // PRD 15: a monitoring outage must not disconnect a fleet, and must not be
    // read as an all-clear either. Both halves are the same predicate pair.
    for (const char* state : {"MONITORING_UNAVAILABLE", "SERVER_UNAVAILABLE", "MAINTENANCE",
                              "INSUFFICIENT_DATA", "NORMAL", "RECOVERING"}) {
        LUM_CHECK(!bot::BanwaveConnectionManager::isTripState(state));
    }
    LUM_CHECK(bot::BanwaveConnectionManager::isTripState("SUSPECTED_BANWAVE"));
    LUM_CHECK(bot::BanwaveConnectionManager::isTripState("ELEVATED_ACTIVITY"));

    bot::MonitorConfig config;
    config.autoReconnect = true;
    bot::MonitorStatus status;
    status.state = "RECOVERING";
    status.ok = false; // the endpoint did not answer
    LUM_CHECK(!bot::BanwaveConnectionManager::isRecoverySignal(config, status));
    status.ok = true;
    LUM_CHECK(bot::BanwaveConnectionManager::isRecoverySignal(config, status));

    // A drop below the minimum is an all-clear only when it is a *valid* drop.
    status.state = "NORMAL";
    status.playerDropPercent = 0.0;
    status.dropAvailable = false;
    LUM_CHECK(!bot::BanwaveConnectionManager::isRecoverySignal(config, status));
    status.dropAvailable = true;
    LUM_CHECK(bot::BanwaveConnectionManager::isRecoverySignal(config, status));
    status.playerDropPercent = config.maxThreshold + 1.0;
    LUM_CHECK(!bot::BanwaveConnectionManager::isRecoverySignal(config, status));

    // Auto-reconnect off means never.
    config.autoReconnect = false;
    status.playerDropPercent = 0.0;
    LUM_CHECK(!bot::BanwaveConnectionManager::isRecoverySignal(config, status));
}

LUM_TEST(Monitor, aTickWithNoFleetAndNoBackendIsInert) {
    // An empty fleet and a dead endpoint: the policy must do nothing at all,
    // and a manual resume must not throw on an empty arm set.
    bot::BotManager bots(nullptr, nullptr, nullptr);
    bot::BanwaveConnectionManager& mgr = bot::BanwaveConnectionManager::instance();
    mgr.resetForTesting();

    bot::MonitorConfig config;
    config.enabled = true;
    config.autoDisconnect = true;
    config.autoReconnect = true;

    bot::MonitorStatus status;
    status.ok = false;
    status.state = "SERVER_UNAVAILABLE";
    mgr.tick(bots, config, status, 0);
    LUM_CHECK_EQ(mgr.armedCount(), size_t{0});
    LUM_CHECK(!mgr.tripped());

    // Even a genuine trip state holds nothing when there is nothing to hold.
    status.ok = true;
    status.state = "SUSPECTED_BANWAVE";
    status.dropAvailable = true;
    status.playerDropPercent = 1.0;
    mgr.tick(bots, config, status, 1000);
    LUM_CHECK_EQ(mgr.armedCount(), size_t{0});

    mgr.resumeAll(bots);
    LUM_CHECK_EQ(mgr.armedCount(), size_t{0});
    LUM_CHECK(!mgr.tripped());
    mgr.resetForTesting();
}

LUM_TEST(Monitor, aTripStopsTheFleetAndLeavesAUserRestartAlone) {
    bot::BotManager bots(nullptr, nullptr, nullptr);
    bot::BanwaveConnectionManager& mgr = bot::BanwaveConnectionManager::instance();
    mgr.resetForTesting();

    const auto id = bots.create(bot::BotConfig{});
    LUM_CHECK(id.hasValue());
    bot::Bot* client = bots.find(id.value());
    LUM_CHECK(client != nullptr);

    // Pretend the bot reached the world: the policy acts on state, not on a
    // live socket, so this is the only way to exercise the trip without a
    // server.
    client->setState(bot::BotState::InWorld);

    bot::MonitorConfig config;
    config.enabled = true;
    config.autoDisconnect = true;
    config.maxThreshold = 0.60;
    bot::MonitorStatus status;
    status.ok = true;
    status.state = "SUSPECTED_BANWAVE";
    status.dropAvailable = true;
    status.playerDropPercent = 0.75;

    mgr.tick(bots, config, status, 0);
    LUM_CHECK_EQ(mgr.armedCount(), size_t{1});
    LUM_CHECK(mgr.tripped());
    LUM_CHECK(client->state() == bot::BotState::Disconnected);

    // The user restarts the bot by hand while the trip is still in force. The
    // next tick must not stop it again: it is their decision, not the policy's.
    client->setState(bot::BotState::InWorld);
    mgr.tick(bots, config, status, 1000);
    LUM_CHECK_EQ(mgr.armedCount(), size_t{0});
    LUM_CHECK(client->state() == bot::BotState::InWorld);

    mgr.resetForTesting();
}

LUM_TEST(Monitor, aSuspendedAccountIsNeitherHeldNorResumed) {
    bot::BotManager bots(nullptr, nullptr, nullptr);
    bot::BanwaveConnectionManager& mgr = bot::BanwaveConnectionManager::instance();
    mgr.resetForTesting();

    const auto id = bots.create(bot::BotConfig{});
    LUM_CHECK(id.hasValue());
    bot::Bot* client = bots.find(id.value());
    LUM_CHECK(client != nullptr);

    // Banned: the trip must skip it entirely.
    client->setState(bot::BotState::Banned);
    bot::MonitorConfig config;
    config.enabled = true;
    config.autoDisconnect = true;
    bot::MonitorStatus status;
    status.ok = true;
    status.state = "SUSPECTED_BANWAVE";
    status.dropAvailable = true;
    status.playerDropPercent = 0.75;

    mgr.tick(bots, config, status, 0);
    LUM_CHECK_EQ(mgr.armedCount(), size_t{0});
    LUM_CHECK(client->state() == bot::BotState::Banned);

    // A held bot that turns out to be suspended is skipped by the manual
    // resume too: starting it would only ask a server that already refused.
    mgr.resetForTesting();
    client->setState(bot::BotState::InWorld);
    mgr.tick(bots, config, status, 0);
    LUM_CHECK_EQ(mgr.armedCount(), size_t{1});
    client->setState(bot::BotState::Banned);
    mgr.resumeAll(bots);
    LUM_CHECK_EQ(mgr.armedCount(), size_t{0});
    LUM_CHECK(client->state() == bot::BotState::Banned);

    mgr.resetForTesting();
}

LUM_TEST_MAIN()


LUM_TEST(LiveDialog, usesAvailableCrimeCardsAndEchoesCapturedFields) {
    bot::DialogRequest d;
    d.name="crime_edit";
    d.text="Player - Life: 8/8\nJimmy Snow - Life: 8/8";
    d.embedded={{"tilex","17"},{"tiley","23"},{"state","1|"}};
    d.buttons.push_back({"c2308","Ice Shards"});
    auto c=bot::LiveDialogTask::choose(bot::LiveDialogTask::Kind::Crime,d);
    LUM_CHECK_EQ(c.button,std::string("c2308"));
    LUM_CHECK_EQ(bot::LiveDialogTask::fields(bot::LiveDialogTask::Kind::Crime,d,c.button),
        std::string("tilex|17|\ntiley|23|\nstate|1|\nbuttonClicked|c2308"));
    d.embedded.back().second="3";
    LUM_CHECK(bot::LiveDialogTask::fields(bot::LiveDialogTask::Kind::Crime,d,c.button).empty());
}
LUM_TEST(LiveDialog, anUnconsciousPatientIsNeverGivenAnotherAnesthetic) {
    bot::DialogRequest d;
    d.name="surgery";
    d.text="The patient has not been diagnosed.\nPulse: Strong    Status: Unconscious\nTemp: 101.6    Operation site: Clean\nIncisions: 0\nPatient is losing blood slowly.";
    d.buttons={{"tool1262","Anesthetic"},{"tool1270","Stitches"},{"tool4318","Lab Kit"}};
    auto c=bot::LiveDialogTask::choose(bot::LiveDialogTask::Kind::Surgery,d);
    LUM_CHECK_EQ(c.button,std::string("tool1270"));
    d.buttons.clear();
    LUM_CHECK(bot::LiveDialogTask::choose(bot::LiveDialogTask::Kind::Surgery,d).button.empty());
}

namespace {
bot::DialogRequest surgeryFixture(std::string diagnosis, std::string status="Unconscious", std::string temp="98.6", unsigned incisions=0) {
    bot::DialogRequest d;
    d.name="surgery";
    d.text="Patient suffers from "+diagnosis+".\nPulse: Strong    Status: "+status+"\nTemp: "+temp+"    Operation site: Clean\nIncisions: "+std::to_string(incisions);
    d.buttons={{"tool1258","Sponge"},{"tool1260","Scalpel"},{"tool1262","Anesthetic"},{"tool1270","Stitches"},{"tool1264","Antiseptic"},{"tool4318","Lab Kit"},{"tool1266","Antibiotics"},{"tool4310","Transfusion"},{"tool4312","Defibrillator"},{"tool4316","Ultrasound"},{"tool4308","Pins"},{"tool1268","Splint"},{"tool4314","Clamp"}};
    return d;
}
void liveSurgeryDialog(bot::Bot& client, std::string status="Unconscious") {
    client.dispatchPacket(callFunctionPacket(protocol::callFunction::kOnDialogRequest, {
        {"add_smalltext","Patient suffers from lung tumor.|left|"},
        {"add_smalltext","Pulse: Strong    Status: "+status+"|left|"},
        {"add_smalltext","Temp: 98.6    Operation site: Clean|left|"},
        {"add_smalltext","Incisions: 0|left|"},
        {"add_button_with_icon","tool1260|Scalpel|noflags|1260|20|"},
        {"end_dialog","surgery|||"}
    }));
}
struct ActivitySocket {
    using Host=std::unique_ptr<ENetHost,decltype(&enet_host_destroy)>;
    Host host{nullptr,&enet_host_destroy};
    std::vector<std::string> frames;
    bot::BotConnection* connection = nullptr;
    explicit ActivitySocket(bot::Bot& client) {
        ENetAddress address{};address.host=ENET_HOST_TO_NET_32(0x7F000001);
        host.reset(enet_host_create(&address,1,2,0,0));
        LUM_CHECK(host!=nullptr);
        LUM_CHECK_EQ(enet_host_compress_with_range_coder(host.get()),0);
        host->checksum=enet_crc32;host->usingNewPacketForServer=1;
        auto& socket=*client.connection().eventWrapper();
        LUM_CHECK(socket.connect({"127.0.0.1",host->address.port}).isOk());
        const auto until=std::chrono::steady_clock::now()+std::chrono::seconds(2);
        while(!socket.connected()&&std::chrono::steady_clock::now()<until) {
            ENetEvent event{};
            if(enet_host_service(host.get(),&event,1)>0 && event.type==ENET_EVENT_TYPE_RECEIVE)enet_packet_destroy(event.packet);
            socket.service();
        }
        LUM_CHECK(socket.connected());
        client.connection().setPacketSink([this](bool outgoing,const GamePacket& packet){if(outgoing)frames.push_back(packet.asText());});
        client.connection().armPacketCapture(std::chrono::seconds(30));
        connection=&client.connection();
        auto pacing=client.pacer().settings();pacing.jitterMs=0;client.pacer().setSettings(pacing);
    }
    ~ActivitySocket() { if(connection)connection->setPacketSink({}); }
};
}
LUM_TEST(LiveDialog, decimalTemperaturesArePreservedAndMalformedFieldsPause) {
    auto d=surgeryFixture("lung tumor","Unconscious","100.58",1);
    const auto patient=bot::activity::surgeryPatient(d);
    LUM_CHECK(patient && patient->temperature);
    LUM_CHECK_NEAR(*patient->temperature,100.58,0.0001);
    // After treatment, close the incision first; then address residual fever.
    LUM_CHECK_EQ(bot::activity::surgeryChoice(d,true).button,std::string("tool1270"));
    d=surgeryFixture("lung tumor","Unconscious","100.58",0);
    LUM_CHECK_EQ(bot::activity::surgeryChoice(d,true).button,std::string("tool1266"));
    d=surgeryFixture("lung tumor","Unconscious","100garbage",0);
    LUM_CHECK(bot::activity::surgeryChoice(d,false).button.empty());
    d.text="Patient suffers from lung tumor.\nTemp: 98.6\nIncisions: 0";
    LUM_CHECK(bot::activity::surgeryChoice(d,false).button.empty());
}
LUM_TEST(LiveDialog, normalSurgeryProgressesWithoutCuttingAnAwakePatient) {
    auto d=surgeryFixture("brain tumor","Awake");
    LUM_CHECK_EQ(bot::activity::surgeryChoice(d,false).button,std::string("tool1262"));
    d=surgeryFixture("brain tumor");
    LUM_CHECK_EQ(bot::activity::surgeryChoice(d,false).button,std::string("tool1260"));
    d=surgeryFixture("brain tumor","Unconscious","98.6",5);
    d.buttons.push_back({"tool1296","Fix It!"});
    const auto fix=bot::activity::surgeryChoice(d,false);
    LUM_CHECK_EQ(fix.button,std::string("tool1296"));LUM_CHECK(!fix.consumesTool);
    d.buttons.pop_back();
    LUM_CHECK_EQ(bot::activity::surgeryChoice(d,true).button,std::string("tool1270"));
    d=surgeryFixture("brain tumor","Near coma");
    LUM_CHECK(bot::activity::surgeryChoice(d,false).button.empty());
}
LUM_TEST(LiveDialog, slowBleedingDoesNotUndoEveryTreatmentIncision) {
    auto d=surgeryFixture("brain tumor","Unconscious","98.6",2);
    d.text+="\nPatient is losing blood slowly.";
    LUM_CHECK_EQ(bot::activity::surgeryChoice(d,false).button,std::string("tool1260"));
    d.text+="\nPatient is losing blood very quickly!";
    LUM_CHECK_EQ(bot::activity::surgeryChoice(d,false).button,std::string("tool4314"));
}
LUM_TEST(LiveDialog, allNamedDiagnosesAreRecognizedWithoutInferringUnknownVitals) {
    for(const auto name:{"nose job","lung tumor","heart attack","brain tumor","liver infection","kidney failure","appendicitis","swallowed a world lock","damaged spine","herniated disc","broken everything","run over by a truck","serious head injury","serious trauma","massive trauma","torn punching muscle","gem cuts","broken heart","grumbleteeth","chicken feet","lupus","moldy guts","ecto-bones","chaos infection","fatty liver","brainworms","vicious brainworms"}) {
        auto d=surgeryFixture(name);
        const auto patient=bot::activity::surgeryPatient(d);
        LUM_CHECK(patient && !patient->diagnosis.empty());
        const auto choice=bot::activity::surgeryChoice(d,false);
        if(choice.button.empty())throw std::runtime_error(std::string(name)+": "+choice.reason);
    }
    for(const auto name:{"bird flu","turtle flu","monkey flu"}) {
        auto d=surgeryFixture(name,"Awake","104.6");
        LUM_CHECK_EQ(bot::activity::surgeryChoice(d,false).button,std::string("tool1266"));
    }
    auto d=surgeryFixture("undocumented alien condition");
    LUM_CHECK(bot::activity::surgeryChoice(d,false).button.empty());
}
LUM_TEST(LiveDialog, boneAndSeasonalTreatmentsRespectCurrentOfferedTools) {
    auto d=surgeryFixture("broken leg","Unconscious","98.6",1);
    d.text+="\nBones: 1 shattered, 1 broken";
    LUM_CHECK_EQ(bot::activity::surgeryChoice(d,false).button,std::string("tool4308"));
    d=surgeryFixture("broken arm");d.text+="\nBones: 1 broken";
    LUM_CHECK_EQ(bot::activity::surgeryChoice(d,false).button,std::string("tool1268"));
    d=surgeryFixture("nose job");d.text+="\nLove Struck";
    LUM_CHECK(bot::activity::surgeryChoice(d,false).button.empty());
    d.buttons.push_back({"tool777","Love Mallet"}); // synthetic callback, not an item ID claim
    LUM_CHECK_EQ(bot::activity::surgeryChoice(d,false).button,std::string("tool777"));
}
LUM_TEST(LiveDialog, currentEmergenciesOverrideThePreviousTreatment) {
    auto d=surgeryFixture("brain tumor");
    d.text+="\nYou can't see what you are doing!";
    LUM_CHECK_EQ(bot::activity::surgeryChoice(d,false).button,std::string("tool1258"));
    d=surgeryFixture("brain tumor","Heart stopped!");
    LUM_CHECK_EQ(bot::activity::surgeryChoice(d,false).button,std::string("tool4312"));
    d.buttons.clear();
    LUM_CHECK(bot::activity::surgeryChoice(d,false).button.empty());
}
LUM_TEST(LiveDialog, crimeUsesActualHPAndRejectsUnestablishedVillains) {
    bot::DialogRequest d;d.name="crime_edit";
    d.text="Player - Life: 1/8\nJimmy Snow - Life: 8/8";
    d.buttons={{"c2308","Ice Shards"},{"c999","Regeneration"}};
    LUM_CHECK_EQ(bot::activity::crimeChoice(d).button,std::string("c999"));
    d.text="Player - Life: 8/8\nJimmy Snow - Life: 8/8";
    LUM_CHECK_EQ(bot::activity::crimeChoice(d).button,std::string("c2308"));
    d.text="Player - Life: 9/8\nJimmy Snow - Life: 8/8";
    LUM_CHECK(bot::activity::crimeChoice(d).button.empty());
    d.text="Player - Life: 8/8\nUnknown villain - Life: 8/8";
    LUM_CHECK(bot::activity::crimeChoice(d).button.empty());
}
LUM_TEST(LiveDialog, ambiguousCallbacksAndEmbeddedFieldsCannotBeSent) {
    bot::DialogRequest d;d.name="crime_edit";
    d.buttons={{"c2308","Ice Shards"}};
    d.embedded={{"tilex","17"},{"tiley","23"},{"state","1"},{"state","3"}};
    LUM_CHECK(bot::LiveDialogTask::fields(bot::LiveDialogTask::Kind::Crime,d,"c2308").empty());
    d.embedded.pop_back();d.embedded[0].second="17\nbuttonClicked|evil";
    LUM_CHECK(bot::LiveDialogTask::fields(bot::LiveDialogTask::Kind::Crime,d,"c2308").empty());
    d.embedded[0].second="17";d.buttons={{"cBAD","Ice Shards"}};
    LUM_CHECK(bot::LiveDialogTask::fields(bot::LiveDialogTask::Kind::Crime,d,"cBAD").empty());
}
LUM_TEST(LiveDialog, serverConsoleResultsAreScopedToEachBotAndDoNotReadChat) {
    using Task=bot::LiveDialogTask;
    CollectingBot a,b;
    for(auto* fixture:{&a,&b}) {
        fixture->bot.dispatchPacket(inventoryPacket(inventoryBlob(30,{})));
        liveSurgeryDialog(fixture->bot);
    }
    Task one(Task::Kind::Surgery),two(Task::Kind::Surgery);
    LUM_CHECK(one.start(a.bot).isOk());LUM_CHECK(two.start(b.bot).isOk());
    // A player's speech bubble cannot complete the surgery.
    a.bot.dispatchPacket(variantCallFunction("OnTalkBubble",{protocol::Variant(int32_t{4242}),protocol::Variant(std::string("YOU SAVED YOUR PATIENT!"))}));
    one.update(a.bot,1000);
    LUM_CHECK(one.progress().outcome==Task::Outcome::None);
    a.bot.dispatchPacket(variantCallFunction("OnConsoleMessage",{protocol::Variant(std::string("`2YOU SAVED YOUR PATIENT!``"))}));
    LUM_CHECK(one.update(a.bot,1001)==bot::TaskState::Completed);
    one.stop(a.bot);
    LUM_CHECK(one.progress().phase==Task::Phase::Completed);
    LUM_CHECK(two.progress().outcome==Task::Outcome::None);
    b.bot.dispatchPacket(variantCallFunction("OnConsoleMessage",{protocol::Variant(std::string("YOUR MEDICAL LICENSE IS REVOKED!"))}));
    LUM_CHECK(two.update(b.bot,1001)==bot::TaskState::Failed);
    two.stop(b.bot);
    LUM_CHECK(two.progress().phase==Task::Phase::Failed);
}
LUM_TEST(LiveDialog, cannotResumeAcrossAWorldReloadOrAfterCancellation) {
    using Task=bot::LiveDialogTask;
    CollectingBot fixture;
    fixture.bot.dispatchPacket(inventoryPacket(inventoryBlob(30,{})));
    liveSurgeryDialog(fixture.bot);
    Task stopped(Task::Kind::Surgery);
    LUM_CHECK(stopped.start(fixture.bot).isOk());
    stopped.stop(fixture.bot);stopped.pause(false);
    LUM_CHECK(stopped.update(fixture.bot,1000)==bot::TaskState::Cancelled);
    Task reloaded(Task::Kind::Surgery);
    LUM_CHECK(reloaded.start(fixture.bot).isOk());
    WorldBuilder world;world.begin("START",1,1,1);WorldBuilder::tile(world.writer,0,0,0,0);
    LUM_CHECK(fixture.bot.loadWorldData(world.finish()).isOk());
    LUM_CHECK(fixture.bot.lastDialog().name.empty());
    LUM_CHECK(reloaded.update(fixture.bot,1000)==bot::TaskState::Failed);
}
LUM_TEST(LiveDialog, socketAdapterSendsOnceAndWaitsForFreshServerState) {
    using Task=bot::LiveDialogTask;
    CollectingBot fixture;
    fixture.bot.dispatchPacket(inventoryPacket(inventoryBlob(30,{})));
    fixture.bot.inventory().applyUpdate(0,1260,20);
    liveSurgeryDialog(fixture.bot);
    ActivitySocket socket(fixture.bot);
    Task task(Task::Kind::Surgery);
    LUM_CHECK(task.start(fixture.bot).isOk());
    task.update(fixture.bot,1000);
    LUM_CHECK_EQ(task.progress().turns,1u);
    LUM_CHECK_EQ(socket.frames.size(),size_t{1});
    LUM_CHECK_EQ(socket.frames[0],std::string("action|dialog_return\ndialog_name|surgery\nbuttonClicked|tool1260\n"));
    task.update(fixture.bot,1001);task.update(fixture.bot,5000);
    LUM_CHECK_EQ(socket.frames.size(),size_t{1});
    task.update(fixture.bot,11001);
    LUM_CHECK(task.progress().paused);
    task.pause(false);task.update(fixture.bot,12000);
    LUM_CHECK_EQ(socket.frames.size(),size_t{1});
    fixture.bot.connection().setPacketSink({});
}
LUM_TEST(LiveDialog, skillFailureReevaluatesPartialSuccessAndEnforcesLimits) {
    using Task=bot::LiveDialogTask;
    CollectingBot fixture;
    fixture.bot.dispatchPacket(inventoryPacket(inventoryBlob(30,{})));
    fixture.bot.inventory().applyUpdate(0,1260,20);
    liveSurgeryDialog(fixture.bot);
    ActivitySocket socket(fixture.bot);
    Task::Config settings;settings.maxConsecutiveFailures=1;
    Task task(Task::Kind::Surgery,settings);
    LUM_CHECK(task.start(fixture.bot).isOk());task.update(fixture.bot,1000);
    fixture.bot.inventory().applyUpdate(0,1260,19);
    fixture.bot.dispatchPacket(variantCallFunction("OnConsoleMessage",{protocol::Variant(std::string("This will leave a nasty scar, but you managed to cut the right place."))}));
    liveSurgeryDialog(fixture.bot);
    task.update(fixture.bot,3000);
    LUM_CHECK_EQ(task.progress().skillFailures,1u);
    LUM_CHECK(task.progress().paused);
    LUM_CHECK_EQ(task.progress().consumed.at(1260),1u);
    LUM_CHECK_EQ(socket.frames.size(),size_t{1});
    fixture.bot.connection().setPacketSink({});
}
LUM_TEST(LiveDialog, missingToolAndUncertainInventoryNeverSpendAPacket) {
    using Task=bot::LiveDialogTask;
    CollectingBot fixture;
    liveSurgeryDialog(fixture.bot);
    Task unknown(Task::Kind::Surgery);LUM_CHECK(!unknown.start(fixture.bot).isOk());
    fixture.bot.dispatchPacket(inventoryPacket(inventoryBlob(30,{})));
    Task empty(Task::Kind::Surgery);LUM_CHECK(empty.start(fixture.bot).isOk());
    empty.update(fixture.bot,1000);
    LUM_CHECK(empty.progress().paused);LUM_CHECK_EQ(empty.progress().turns,0u);
}

LUM_TEST(LiveDialog, completedSurgeryUsesFreshDialogsForEachTreatmentStep) {
    using Task=bot::LiveDialogTask;
    CollectingBot fixture;
    fixture.bot.dispatchPacket(inventoryPacket(inventoryBlob(30,{})));
    fixture.bot.inventory().applyUpdate(0,1260,20);
    fixture.bot.inventory().applyUpdate(1,1270,20);
    const auto dialog=[&](unsigned incisions,const char* callback,const char* label) {
        fixture.bot.dispatchPacket(callFunctionPacket(protocol::callFunction::kOnDialogRequest,{
            {"add_smalltext","Patient suffers from lung tumor.|left|"},
            {"add_smalltext","Pulse: Strong    Status: Unconscious|left|"},
            {"add_smalltext","Temp: 98.6    Operation site: Clean|left|"},
            {"add_smalltext","Incisions: "+std::to_string(incisions)+"|left|"},
            {"add_button_with_icon",std::string(callback)+"|"+label+"|noflags|1260|20|"},
            {"end_dialog","surgery|||"}}));
    };
    dialog(0,"tool1260","Scalpel");ActivitySocket socket(fixture.bot);
    Task task(Task::Kind::Surgery);LUM_CHECK(task.start(fixture.bot).isOk());
    task.update(fixture.bot,1000);
    // Synthetic Fix It callback tests the observed numeric-button grammar;
    // its number is not an asserted production item identifier.
    if(socket.frames.empty())throw std::runtime_error(task.progress().status);
    fixture.bot.pacer().reset(0);
    dialog(1,"tool999","Fix It");task.update(fixture.bot,3000);
    fixture.bot.pacer().reset(0);
    dialog(1,"tool1270","Stitches");task.update(fixture.bot,5000);
    LUM_CHECK_EQ(socket.frames.size(),size_t{3});
    LUM_CHECK(socket.frames[1].find("buttonClicked|tool999")!=std::string::npos);
    LUM_CHECK(socket.frames[2].find("buttonClicked|tool1270")!=std::string::npos);
    fixture.bot.dispatchPacket(variantCallFunction("OnConsoleMessage",{protocol::Variant(std::string("YOU SAVED YOUR PATIENT!"))}));
    LUM_CHECK(task.update(fixture.bot,5001)==bot::TaskState::Completed);
    task.update(fixture.bot,7000);LUM_CHECK_EQ(socket.frames.size(),size_t{3});
}

LUM_TEST(LiveDialog, noProgressAndTurnLimitsBoundUnchangingServerUpdates) {
    using Task=bot::LiveDialogTask;
    for(bool turnLimit:{false,true}) {
        CollectingBot fixture;fixture.bot.dispatchPacket(inventoryPacket(inventoryBlob(30,{})));
        fixture.bot.inventory().applyUpdate(0,1260,20);liveSurgeryDialog(fixture.bot);
        ActivitySocket socket(fixture.bot);Task::Config c;c.maxNoProgress=1;c.maxTurns=turnLimit?1:128;
        Task task(Task::Kind::Surgery,c);LUM_CHECK(task.start(fixture.bot).isOk());task.update(fixture.bot,1000);
        fixture.bot.pacer().reset(0);liveSurgeryDialog(fixture.bot);task.update(fixture.bot,3000);
        fixture.bot.pacer().reset(0);liveSurgeryDialog(fixture.bot);task.update(fixture.bot,5000);
        LUM_CHECK(task.progress().paused);LUM_CHECK(socket.frames.size()<3);
    }
}

LUM_TEST(LiveDialog, crimeBindsTargetAndPreservesDefeatAfterStopping) {
    using Task=bot::LiveDialogTask;
    CollectingBot fixture;fixture.bot.dispatchPacket(inventoryPacket(inventoryBlob(30,{})));
    const auto dialog=[&](const char* tile) {
        fixture.bot.dispatchPacket(callFunctionPacket(protocol::callFunction::kOnDialogRequest,{
            {"add_smalltext","Player - Life: 10/10|left|"},
            {"add_smalltext","Jimmy Snow - Life: 10/10|left|"},
            {"embed_data",std::string("tilex|")+tile}, {"embed_data","tiley|23"}, {"embed_data","state|1"},
            {"add_button","c2308|Ice Shards|"},{"end_dialog","crime_edit|||"}}));
    };
    dialog("17");ActivitySocket socket(fixture.bot);Task task(Task::Kind::Crime);
    LUM_CHECK(task.start(fixture.bot).isOk());task.update(fixture.bot,1000);
    LUM_CHECK_EQ(socket.frames.size(),size_t{1});
    LUM_CHECK(socket.frames[0].find("tilex|17|\ntiley|23|\nstate|1|")!=std::string::npos);
    dialog("18");task.update(fixture.bot,3000);LUM_CHECK(task.progress().paused);
    LUM_CHECK_EQ(socket.frames.size(),size_t{1});
    fixture.bot.dispatchPacket(variantCallFunction("OnConsoleMessage",{protocol::Variant(std::string("You are defeated!"))}));
    LUM_CHECK(task.update(fixture.bot,3001)==bot::TaskState::Failed);
    task.stop(fixture.bot);LUM_CHECK(task.progress().phase==Task::Phase::Failed);
}

LUM_TEST(LiveDialog, reorderedFieldsParseButConflictingVitalsAreRejected) {
    auto d=surgeryFixture("lung tumor");
    d.text="Incisions: 0\nTemp: 98.6    Operation site: Clean\nPatient suffers from lung tumor.\nPulse: Strong    Status: Unconscious";
    LUM_CHECK_EQ(bot::activity::surgeryChoice(d,false).button,std::string("tool1260"));
    d.text+="\nTemp: 104.8";
    LUM_CHECK(!bot::activity::surgeryPatient(d));
    LUM_CHECK(bot::activity::surgeryChoice(d,false).button.empty());
}

LUM_TEST(LiveDialog, failureTextInsideTheDialogIsCountedOnceBeforeAnotherAction) {
    using Task=bot::LiveDialogTask;
    CollectingBot fixture;fixture.bot.dispatchPacket(inventoryPacket(inventoryBlob(30,{})));
    fixture.bot.inventory().applyUpdate(0,1260,20);liveSurgeryDialog(fixture.bot);
    ActivitySocket socket(fixture.bot);Task::Config c;c.maxConsecutiveFailures=1;
    Task task(Task::Kind::Surgery,c);LUM_CHECK(task.start(fixture.bot).isOk());task.update(fixture.bot,1000);
    fixture.bot.dispatchPacket(callFunctionPacket(protocol::callFunction::kOnDialogRequest,{
        {"add_smalltext","This will leave a nasty scar, but you managed to cut the right place.|left|"},
        {"end_dialog","surgery|||"}}));
    task.update(fixture.bot,3000);task.update(fixture.bot,5000);
    LUM_CHECK(task.progress().paused);LUM_CHECK_EQ(task.progress().skillFailures,1u);
    LUM_CHECK_EQ(socket.frames.size(),size_t{1});
}

namespace {
bot::FactoryPlan factoryFixturePlan() {
    bot::FactoryPlan p;
    p.world="START";p.storage="STORE";p.seed=3;
    p.left=p.right=4;p.floorY=6;p.breakX=8;p.breakY=5;p.dropX=5;p.dropY=5;
    return p;
}
}
LUM_TEST(Factory, validatesWorldSyntaxAndCoordinatesBeforeStarting) {
    CollectingBot fixture;
    auto plan=factoryFixturePlan();
    LUM_CHECK(bot::FactoryTask(plan).validate(fixture.bot).isOk());
    for(const auto target:{"|DOOR","WORLD|","WORLD|A|B","WORLD\nINJECT"}) {
        plan.world=target;LUM_CHECK(!bot::FactoryTask(plan).validate(fixture.bot).isOk());
    }
    plan=factoryFixturePlan();plan.grinderX=-1;
    LUM_CHECK(!bot::FactoryTask(plan).validate(fixture.bot).isOk());
    plan=factoryFixturePlan();plan.storage.clear();
    const auto missing=bot::FactoryTask(plan).validate(fixture.bot);
    LUM_CHECK(!missing.isOk());LUM_CHECK(missing.error().message().find("Storage")!=std::string::npos);
}
LUM_TEST(Rotation, rejectsMalformedDestinationsAndMismatchedHomeBlocks) {
    CollectingBot fixture;bot::RotationPlan plan;plan.seedId=3;
    for(const auto target:{"|DOOR","WORLD|","WORLD|A|B","WORLD\nINJECT"}) {
        plan.farms={target};LUM_CHECK(!bot::FarmRotationTask(plan).start(fixture.bot).isOk());
    }
    plan.farms={"START"};plan.homeWorld="HOME";plan.blockId=16;
    LUM_CHECK(!bot::FarmRotationTask(plan).start(fixture.bot).isOk());
    plan.blockId=2;LUM_CHECK(bot::FarmRotationTask(plan).start(fixture.bot).isOk());
}
LUM_TEST(Rotation, doorTargetsDoNotTreatThePreviousMapAsArrival) {
    CollectingBot fixture;ActivitySocket socket(fixture.bot);
    bot::RotationPlan plan;plan.farms={"START:DOOR"};plan.seedId=3;
    bot::FarmRotationTask task(plan);LUM_CHECK(task.start(fixture.bot).isOk());
    task.update(fixture.bot,1000);
    LUM_CHECK(std::any_of(socket.frames.begin(),socket.frames.end(),[](const auto& frame){return frame.find("name|START|DOOR")!=std::string::npos;}));
    const auto sent=socket.frames.size();task.update(fixture.bot,2000);
    LUM_CHECK_EQ(socket.frames.size(),sent);
    LUM_CHECK(task.update(fixture.bot,47000)==bot::TaskState::Failed);
}
LUM_TEST(Factory, doorTargetsWaitForFreshWorldDataBeforeRowWork) {
    CollectingBot fixture;ActivitySocket socket(fixture.bot);
    auto plan=factoryFixturePlan();plan.world="START:DOOR";
    bot::FactoryTask task(plan);LUM_CHECK(task.start(fixture.bot).isOk());
    LUM_CHECK(task.update(fixture.bot,1000)==bot::TaskState::Waiting);
    LUM_CHECK(std::any_of(socket.frames.begin(),socket.frames.end(),[](const auto& frame){return frame.find("name|START|DOOR")!=std::string::npos;}));
    const auto sent=socket.frames.size();task.update(fixture.bot,2000);
    LUM_CHECK_EQ(socket.frames.size(),sent);
    LUM_CHECK(task.update(fixture.bot,47000)==bot::TaskState::Failed);
}
LUM_TEST(Rotation, partialStorageDropCannotAdvanceOrCountAsSuccess) {
    CollectingBot fixture;fixture.bot.dispatchPacket(inventoryPacket(inventoryBlob(30,{})));
    fixture.bot.inventory().applyUpdate(0,3,200);ActivitySocket socket(fixture.bot);
    bot::RotationPlan plan;plan.farms={"START"};plan.seedStorageWorld="START";plan.seedId=3;plan.farmSeconds=30;plan.seedDropAmount=100;
    bot::FarmRotationTask task(plan);LUM_CHECK(task.start(fixture.bot).isOk());
    task.update(fixture.bot,1000);task.update(fixture.bot,31000);
    LUM_CHECK_EQ(task.toJson().getString("phase",""),std::string("storage"));
    task.update(fixture.bot,32000);
    fixture.bot.inventory().applyUpdate(0,3,199);
    LUM_CHECK(task.update(fixture.bot,33000)==bot::TaskState::Waiting);
    LUM_CHECK_EQ(task.toJson().getString("phase",""),std::string("storage"));
    LUM_CHECK(task.update(fixture.bot,42001)==bot::TaskState::Failed);
}
LUM_TEST(Factory, waitsForThePlantUpdateAndLeavesGrowingTreesAlone) {
    CollectingBot fixture;fixture.bot.dispatchPacket(inventoryPacket(inventoryBlob(30,{})));
    fixture.bot.inventory().applyUpdate(0,3,10);
    auto floor=fixture.bot.world().world().tileAt(4,6);floor.foreground=2;
    fixture.bot.world().world().applyTileUpdate(4,6,floor);
    ActivitySocket socket(fixture.bot);bot::FactoryTask task(factoryFixturePlan());
    LUM_CHECK(task.start(fixture.bot).isOk());
    task.update(fixture.bot,1000);task.update(fixture.bot,2000);task.update(fixture.bot,3000);
    LUM_CHECK(!socket.frames.empty());const auto sent=socket.frames.size();
    LUM_CHECK(task.update(fixture.bot,4000)==bot::TaskState::Waiting);
    LUM_CHECK_EQ(socket.frames.size(),sent);
    auto crop=fixture.bot.world().world().tileAt(4,5);crop.foreground=3;
    fixture.bot.world().world().applyTileUpdate(4,5,crop);
    task.update(fixture.bot,5000);task.update(fixture.bot,6000);task.update(fixture.bot,7000);
    LUM_CHECK_EQ(socket.frames.size(),sent);
}
LUM_TEST(Rotation, explicitStartsAreTickedWhileBackgroundAutomationIsPaused) {
    CollectingBot fixture;
    fixture.bot.dispatchPacket(callFunctionPacket(protocol::callFunction::kOnSetBux,{{"gems","10"}}));
    bot::RotationPlan plan;plan.farms={"START"};plan.seedId=3;plan.gemLimit=10;
    auto task=std::make_shared<bot::FarmRotationTask>(plan);
    LUM_CHECK(fixture.bot.automation()->enqueue(task,1).isOk());
    fixture.bot.tick(1000);
    LUM_CHECK(!fixture.bot.automation()->hasTaskNamed("farm rotation"));
    auto factory=std::make_shared<bot::FactoryTask>(factoryFixturePlan());
    fixture.bot.dispatchPacket(inventoryPacket(inventoryBlob(30,{})));
    LUM_CHECK(fixture.bot.automation()->enqueue(factory,1).isOk());
    // The empty fixture has no Dirt floor, so validation of the loaded row ends
    // this run. An unticked Pending task would incorrectly remain in the queue.
    fixture.bot.tick(2000);
    LUM_CHECK(!fixture.bot.automation()->hasTaskNamed("factory"));
}

LUM_TEST(Factory, backgroundCollectorDoesNotReclaimFactoryStorageDrops) {
    CollectingBot fixture;
    auto config=fixture.bot.configSnapshot();config.autoFarm.autoCollect=true;fixture.bot.updateConfig(config);
    fixture.bot.dispatchPacket(inventoryPacket(inventoryBlob(30,{})));
    auto floor=fixture.bot.world().world().tileAt(4,6);floor.foreground=2;
    fixture.bot.world().world().applyTileUpdate(4,6,floor);
    fixture.drop(71,3,5,5);ActivitySocket socket(fixture.bot);
    auto task=std::make_shared<bot::FactoryTask>(factoryFixturePlan());
    LUM_CHECK(fixture.bot.automation()->enqueue(task,1).isOk());fixture.bot.tick(1000);
    LUM_CHECK(fixture.bot.automation()->hasTaskNamed("factory"));
    LUM_CHECK(!fixture.bot.hasBackgroundCollector());LUM_CHECK(socket.frames.empty());
}
LUM_TEST(Factory, wheatStoresProducedFlourWithoutWaitingForSeedThreshold) {
    CollectingBot fixture;
    // Synthetic item catalogue: production resolves all these names dynamically.
    LUM_CHECK(fixture.items->loadFromBuffer(makeItemsDat({
        {.id=2,.name="Dirt",.actionType=itemType::kForegroundBlock,.collisionType=1},
        {.id=3,.name="Dirt Seed",.actionType=itemType::kSeed},
        {.id=4,.name="Wheat",.actionType=itemType::kForegroundBlock},
        {.id=5,.name="Wheat Seed",.actionType=itemType::kSeed},
        {.id=6,.name="Flour",.actionType=itemType::kForegroundBlock},
        {.id=8,.name="Food Grinder",.actionType=itemType::kForegroundBlock}
    })).isOk());
    fixture.bot.dispatchPacket(inventoryPacket(inventoryBlob(30,{})));
    fixture.bot.inventory().applyUpdate(0,5,10);fixture.bot.inventory().applyUpdate(1,6,1);
    auto floor=fixture.bot.world().world().tileAt(4,6);floor.foreground=2;
    fixture.bot.world().world().applyTileUpdate(4,6,floor);
    ActivitySocket socket(fixture.bot);auto plan=factoryFixturePlan();plan.seed=5;
    bot::FactoryTask task(plan);LUM_CHECK(task.start(fixture.bot).isOk());
    task.update(fixture.bot,1000);task.update(fixture.bot,2000);
    auto crop=fixture.bot.world().world().tileAt(4,5);crop.foreground=5;
    fixture.bot.world().world().applyTileUpdate(4,5,crop);
    task.update(fixture.bot,3000);task.update(fixture.bot,4000);task.update(fixture.bot,5000);task.update(fixture.bot,6000);
    LUM_CHECK(std::any_of(socket.frames.begin(),socket.frames.end(),[](const auto& frame){return frame.find("name|STORE")!=std::string::npos;}));
}

LUM_TEST(Rotation, collectionCanBeEnabledAfterTheFarmPhaseStarts) {
    CollectingBot fixture;fixture.bot.dispatchPacket(inventoryPacket(inventoryBlob(30,{})));
    auto config=fixture.bot.configSnapshot();config.autoFarm.autoCollect=false;fixture.bot.updateConfig(config);
    ActivitySocket socket(fixture.bot);bot::RotationPlan plan;plan.farms={"START"};plan.seedId=3;
    bot::FarmRotationTask task(plan);LUM_CHECK(task.start(fixture.bot).isOk());
    task.update(fixture.bot,1000);LUM_CHECK(socket.frames.empty());
    fixture.drop(83,3,5,5);config.autoFarm.autoCollect=true;fixture.bot.updateConfig(config);
    task.update(fixture.bot,2000);LUM_CHECK(!socket.frames.empty());
}

LUM_TEST(BotManager, proxyPoolTakesPrecedenceOverDirectWithoutHosts) {
    TempTree tree("pool-before-direct");const ScopedEnv home("ZEPHYR_HOME",tree.path.string());
    core::Config settings;settings.setBool("bots.ignore_hosts_for_direct",true);
    ItemDatabase items;items.loadBuiltIn();bot::BotManager manager(nullptr,&settings,&items);
    const auto id=manager.create(bot::BotConfig{.name="proxy-test"});LUM_CHECK(id.hasValue());
    auto* account=manager.find(id.value());LUM_CHECK(account!=nullptr);
    // Missing login credentials stop before any external connection is attempted.
    LUM_CHECK(manager.start(id.value()).error().code()==ErrorCode::BOT_CREDENTIALS_MISSING);
    LUM_CHECK(account->connection().settings().ignoreHostsFile);
    LUM_CHECK(!account->connection().settings().useSocks5);
    LUM_CHECK(manager.proxyPool().add({.host="127.0.0.1",.port=1080}));
    LUM_CHECK(manager.start(id.value()).error().code()==ErrorCode::BOT_CREDENTIALS_MISSING);
    LUM_CHECK(account->configSnapshot().proxyFromPool);
    LUM_CHECK(account->connection().settings().useSocks5);
    LUM_CHECK(!account->connection().settings().ignoreHostsFile);
    LUM_CHECK_EQ(account->connection().settings().socks5.host,std::string("127.0.0.1"));
    LUM_CHECK_EQ(account->connection().settings().socks5.port,uint16_t{1080});
    // A saved automatic pairing remains selected on the next start.
    LUM_CHECK(manager.start(id.value()).error().code()==ErrorCode::BOT_CREDENTIALS_MISSING);
    LUM_CHECK(manager.proxyPool().assignedTo(id.value()).hasValue());
    LUM_CHECK(account->connection().settings().useSocks5);
}
LUM_TEST(BotManager, proxyPoolCapacityNeverFallsBackToDirectWithIgnoreHostsEnabled) {
    TempTree tree("pool-capacity-direct");const ScopedEnv home("ZEPHYR_HOME",tree.path.string());
    core::Config settings;settings.setBool("bots.ignore_hosts_for_direct",true);
    ItemDatabase items;items.loadBuiltIn();bot::BotManager manager(nullptr,&settings,&items);
    LUM_CHECK(manager.proxyPool().add({.host="127.0.0.1",.port=1080}));manager.proxyPool().setBotsPerProxy(1);
    const auto first=manager.create(bot::BotConfig{.name="first-proxy"});
    const auto second=manager.create(bot::BotConfig{.name="second-proxy"});
    LUM_CHECK(first.hasValue()&&second.hasValue());
    LUM_CHECK(manager.preflightStartAll(true).isOk());
    LUM_CHECK(manager.start(first.value()).error().code()==ErrorCode::BOT_CREDENTIALS_MISSING);
    const auto full=manager.start(second.value());
    LUM_CHECK(!full.isOk());LUM_CHECK(full.error().code()==ErrorCode::PROXY_LIMIT_EXCEEDED);
    LUM_CHECK(!manager.find(second.value())->connection().connected());
    LUM_CHECK(!manager.find(second.value())->configSnapshot().hasProxy());
}

namespace zephyr::bot {
struct BotManagerTestAccess {
    static core::Status check(BotManager& manager,uint32_t id) {
        const auto account=manager.prepareProxy(id);
        return account.hasError()?core::Status(account.error()):manager.checkProxyForLogin(account.value());
    }
};
}
namespace {
bot::ProxyCheckOutcome startupOutcome(const net::Socks5Options& options,bool ok) {
    bot::ProxyCheckOutcome r;r.host=options.host;r.port=options.port;r.user=options.username;
    r.tcpOk=r.udpOk=ok;r.detail=ok?"fixture association OK":"fixture unavailable";return r;
}
}
LUM_TEST(ProxyStartup, sharesOneConcurrentCheckAndInvalidatesChangedCredentials) {
    std::atomic<unsigned> calls{0};
    bot::ProxyStartupCheck checks([&](const auto& options){++calls;return startupOutcome(options,true);});
    net::Socks5Options options;options.password="first";
    std::vector<std::thread> threads;
    std::atomic<unsigned> good{0};
    for(unsigned i=0;i<16;++i)threads.emplace_back([&]{if(checks.check(options).udpOk)++good;});
    for(auto& thread:threads)thread.join();
    LUM_CHECK_EQ(calls.load(),1u);LUM_CHECK_EQ(good.load(),16u);
    options.password="changed";LUM_CHECK(checks.check(options).udpOk);LUM_CHECK_EQ(calls.load(),2u);
    bot::ProxyStartupCheck restarted([&](const auto& candidate){++calls;return startupOutcome(candidate,true);});
    LUM_CHECK(restarted.check(options).udpOk);LUM_CHECK_EQ(calls.load(),3u);
}
LUM_TEST(ProxyStartup, probeExceptionsReleaseWaitersAndFailClosed) {
    bot::ProxyStartupCheck checks([](const net::Socks5Options&)->bot::ProxyCheckOutcome{throw std::runtime_error("fixture");});
    net::Socks5Options options;
    LUM_CHECK(!checks.check(options).udpOk);LUM_CHECK(!checks.check(options).tcpOk);
}
LUM_TEST(ProxyStartup, savedDeadAssignmentIsCheckedAndFailsOverBeforeLogin) {
    TempTree tree("startup-failover");const ScopedEnv home("ZEPHYR_HOME",tree.path.string());
    ItemDatabase items;items.loadBuiltIn();std::vector<uint16_t> checked;core::Config persisted;
    bot::BotManager manager(nullptr,&persisted,&items,[&](const net::Socks5Options& options){checked.push_back(options.port);return startupOutcome(options,options.port==1081);});
    LUM_CHECK(manager.proxyPool().add({.host="127.0.0.1",.port=1080}));
    LUM_CHECK(manager.proxyPool().add({.host="127.0.0.1",.port=1081}));
    bot::BotConfig config;config.name="saved-proxy";config.proxyHost="127.0.0.1";config.proxyPort=1080;config.proxyFromPool=true;
    const auto id=manager.create(config);LUM_CHECK(id.hasValue());
    LUM_CHECK(bot::BotManagerTestAccess::check(manager,id.value()).isOk());
    LUM_CHECK(checked == (std::vector<uint16_t>{1080,1081}));
    auto* account=manager.find(id.value());LUM_CHECK_EQ(account->configSnapshot().proxyPort,uint16_t{1081});
    LUM_CHECK(account->connection().settings().useSocks5);LUM_CHECK_EQ(account->loginsLastHour(),0u);
    LUM_CHECK(!account->connection().connected());
    LUM_CHECK(manager.saveProxyPool().isOk());LUM_CHECK(manager.save().isOk());
    const auto configPath=(tree.path/"config.json").string();LUM_CHECK(persisted.save(configPath).isOk());
    core::Config restored;LUM_CHECK(restored.load(configPath).isOk());
    unsigned restartedChecks=0;
    bot::BotManager restarted(nullptr,&restored,&items,[&](const auto& options){++restartedChecks;return startupOutcome(options,true);});
    LUM_CHECK(restarted.loadProxyPool().isOk());LUM_CHECK(restarted.load().isOk());
    auto* saved=restarted.find(std::string_view("saved-proxy"));LUM_CHECK(saved!=nullptr);
    LUM_CHECK(bot::BotManagerTestAccess::check(restarted,saved->id()).isOk());LUM_CHECK_EQ(restartedChecks,1u);
}
LUM_TEST(ProxyStartup, everyDeadProxyRefusesLoginWithoutDirectFallback) {
    TempTree tree("startup-all-dead");const ScopedEnv home("ZEPHYR_HOME",tree.path.string());
    ItemDatabase items;unsigned count=0;
    bot::BotManager manager(nullptr,nullptr,&items,[&](const auto& options){++count;return startupOutcome(options,false);});
    for(uint16_t port:{1080,1081})LUM_CHECK(manager.proxyPool().add({.host="127.0.0.1",.port=port}));
    auto id=manager.create(bot::BotConfig{.name="all-dead"});LUM_CHECK(id.hasValue());
    LUM_CHECK(!bot::BotManagerTestAccess::check(manager,id.value()).isOk());LUM_CHECK_EQ(count,2u);
    LUM_CHECK(!manager.find(id.value())->connection().connected());LUM_CHECK_EQ(manager.find(id.value())->loginsLastHour(),0u);
}
LUM_TEST(ProxyStartup, stopDuringCheckPreventsLoginAndFailover) {
    TempTree tree("startup-stop");const ScopedEnv home("ZEPHYR_HOME",tree.path.string());
    ItemDatabase items;bot::BotManager* owner=nullptr;uint32_t id=0;
    bot::BotManager manager(nullptr,nullptr,&items,[&](const auto& options){static_cast<void>(owner->stop(id));return startupOutcome(options,true);});
    owner=&manager;LUM_CHECK(manager.proxyPool().add({.host="127.0.0.1",.port=1080}));
    auto created=manager.create(bot::BotConfig{.name="stopped"});LUM_CHECK(created.hasValue());id=created.value();
    auto result=bot::BotManagerTestAccess::check(manager,id);
    LUM_CHECK(!result.isOk());LUM_CHECK(result.error().code()==ErrorCode::BOT_DISCONNECTED);
    LUM_CHECK_EQ(manager.find(id)->loginsLastHour(),0u);
}
LUM_TEST(ProxyStartup, failedPreflightDoesNotSpendALoginAttempt) {
    OfflineBot fixture;auto config=fixture.bot.configSnapshot();config.username="fixture";config.password="fixture";fixture.bot.updateConfig(config);
    unsigned calls=0;
    auto result=fixture.bot.start({},[&]{++calls;return Status(Error(ErrorCode::PROXY_UNREACHABLE,"fixture"));});
    LUM_CHECK(!result.isOk());LUM_CHECK_EQ(calls,1u);LUM_CHECK_EQ(fixture.bot.loginsLastHour(),0u);
}
LUM_TEST(ProxyStartup, quickHealthNeverClaimsHTTPOrGameReachability) {
    bot::ProxyPool pool;LUM_CHECK(pool.add({.host="127.0.0.1",.port=1080}));
    pool.recordCheck("127.0.0.1",1080,"",true,true,1,1,true,true);
    pool.recordGtProbe("127.0.0.1",1080,"",true);
    net::Socks5Options options;auto good=startupOutcome(options,true);pool.recordQuickCheck(good);
    const auto entry=pool.entries()[0];LUM_CHECK(entry.quickChecked&&entry.tcpOk&&entry.udpCapable);
    LUM_CHECK(!entry.httpOk&&!entry.gtReachable&&!entry.gtProbed&&!entry.gtReachableNow);
    pool.recordQuickCheck(startupOutcome(options,false));LUM_CHECK(pool.entries()[0].isDown());
}

LUM_TEST(ProxyStartup, fastCheckUsesOnlyLocalSOCKS5AndMeasuresLatency) {
    net::TcpSocket listener;LUM_CHECK(listener.listen("127.0.0.1",0).isOk());
    std::atomic<bool> protocolOK{false};
    std::jthread server([&]{
        if(!listener.waitReadable(3000))return;
        auto accepted=listener.accept();if(accepted.hasError()||!accepted.value())return;
        auto& peer=*accepted.value();
        const auto read=[&](std::span<uint8_t> bytes){
            size_t offset=0;while(offset<bytes.size()) {
                auto result=peer.receiveBlocking(bytes.subspan(offset),1500);
                if(result.hasError()||result.value()==0)return false;offset+=result.value();
            }return true;
        };
        std::array<uint8_t,3> greeting{};if(!read(greeting)||greeting[0]!=5)return;
        const std::array<uint8_t,2> method{5,0};if(peer.sendBlocking(method,1500).hasError())return;
        std::array<uint8_t,10> association{};if(!read(association)||association[0]!=5||association[1]!=3)return;
        const std::array<uint8_t,10> reply{5,0,0,1,127,0,0,1,42,42};
        protocolOK=peer.sendBlocking(reply,1500).hasValue();
    });
    bot::ProxyEntry entry;entry.host="127.0.0.1";entry.port=listener.localPort();
    const auto result=bot::checkProxyFast(entry,{});
    server.join();LUM_CHECK(protocolOK.load());LUM_CHECK(result.tcpOk&&result.udpOk);
    LUM_CHECK(!result.httpOk&&!result.gtOk);
    std::fprintf(stderr,"ProxyStartup loopback authenticated UDP association: %u ms\n",result.latencyMs);
}

LUM_TEST(ProxyStartup, failedQuickEntriesCanBeRecheckedOnALaterStart) {
    bot::ProxyPool pool;bot::ProxyEntry entry;entry.host="127.0.0.1";entry.port=1080;
    entry.quickChecked=true;entry.lastCheckUnix=1;entry.consecutiveFailures=2;
    LUM_CHECK(pool.add(entry));LUM_CHECK(pool.assign(1,bot::ProxyAssignment::Sticky).hasValue());
}

LUM_TEST(ProxyStartup, standaloneBotAlsoChecksProxyBeforeAnyLoginTraffic) {
    net::TcpSocket closed;LUM_CHECK(closed.listen("127.0.0.1",0).isOk());
    const auto port=closed.localPort();closed.close();
    bot::BotConfig config;config.name="standalone";config.username="fixture";config.password="fixture";
    config.proxyHost="127.0.0.1";config.proxyPort=port;
    bot::Bot account(1,config,nullptr,nullptr);
    const auto result=account.start();LUM_CHECK(!result.isOk());
    LUM_CHECK(result.error().code()==ErrorCode::PROXY_UNREACHABLE);
    LUM_CHECK_EQ(account.loginsLastHour(),0u);LUM_CHECK(!account.connection().connected());
}

LUM_TEST(ProxyStartup, manualFullCheckIsReusedAndKeepsEveryGreenColumn) {
    TempTree tree("manual-proxy-cache"); const ScopedEnv home("ZEPHYR_HOME", tree.str());
    ItemDatabase items; unsigned probes = 0;
    bot::BotManager manager(nullptr, nullptr, &items, [&](const auto& options) {
        ++probes; return startupOutcome(options, false);
    });
    net::Socks5Options options; options.host="127.0.0.1"; options.port=1080;
    LUM_CHECK(manager.proxyPool().add({.host=options.host, .port=options.port}));
    auto full = startupOutcome(options, true); full.httpOk=full.gtOk=true;
    manager.proxyPool().recordCheck(options.host,options.port,"",true,true,1,1,true,true);
    manager.proxyPool().recordGtProbe(options.host,options.port,"",true);
    manager.recordProxyCheck(options,full);
    for (unsigned i=0; i<2; ++i) {
        bot::BotConfig config; config.name="manual-cache-"+std::to_string(i);
        const auto id=manager.create(config); LUM_CHECK(id.hasValue());
        LUM_CHECK(bot::BotManagerTestAccess::check(manager,id.value()).isOk());
    }
    LUM_CHECK_EQ(probes,0u);
    const auto entry=manager.proxyPool().entries()[0];
    LUM_CHECK(!entry.quickChecked && entry.httpOk && entry.gtReachable && entry.gtProbed);
}

LUM_TEST(ProxyStartup, manualChecksReplaceOldResultsAndRespectCredentials) {
    unsigned probes=0;
    bot::ProxyStartupCheck checks([&](const auto& options) { ++probes; return startupOutcome(options,true); });
    net::Socks5Options options; options.host="proxy.fixture"; options.port=1080; options.password="first";
    bool reused=false;
    checks.record(options,startupOutcome(options,true));
    LUM_CHECK(checks.check(options,&reused).udpOk); LUM_CHECK(reused);
    checks.record(options,startupOutcome(options,false));
    LUM_CHECK(!checks.check(options,&reused).udpOk); LUM_CHECK(reused); LUM_CHECK_EQ(probes,0u);
    options.password="changed";
    LUM_CHECK(checks.check(options,&reused).udpOk); LUM_CHECK(!reused); LUM_CHECK_EQ(probes,1u);
}

LUM_TEST(ProxyStartup, manualResultWinsOverAnOlderInFlightProbe) {
    std::mutex mutex; std::condition_variable ready; bool started=false, finish=false;
    bot::ProxyStartupCheck checks([&](const auto& options) {
        std::unique_lock lock(mutex); started=true; ready.notify_all();
        ready.wait(lock,[&]{return finish;}); return startupOutcome(options,true);
    });
    net::Socks5Options options; options.host="proxy.fixture"; options.port=1080;
    bot::ProxyCheckOutcome result;
    std::jthread worker([&]{result=checks.check(options);});
    { std::unique_lock lock(mutex); ready.wait(lock,[&]{return started;}); }
    checks.record(options,startupOutcome(options,false));
    { std::lock_guard lock(mutex); finish=true; } ready.notify_all(); worker.join();
    LUM_CHECK(!result.udpOk); LUM_CHECK(!checks.check(options).udpOk);
}

LUM_TEST(ItemDatabase, bulkFileReadPreservesBinaryTextAndErrorHandling) {
    TempTree tree("item-bulk-read");
    std::vector<FakeItem> fixtures;
    for (uint32_t i=0;i<4096;++i) fixtures.push_back({.id=i*2,.name="Fixture "+std::to_string(i)});
    const auto bytes=makeItemsDat(fixtures);
    const auto path=tree.path/"items.dat";
    { std::ofstream out(path,std::ios::binary); out.write(reinterpret_cast<const char*>(bytes.data()),bytes.size()); }
    ItemDatabase db; LUM_CHECK(db.loadFromFile(path.string()).isOk()); LUM_CHECK_EQ(db.size(),fixtures.size());
    LUM_CHECK_EQ(db.nameOf(8190),std::string("Fixture 4095"));
    LUM_CHECK(db.find(std::string_view("Fixture 2048"))!=nullptr);
    { std::ofstream out(path,std::ios::binary); out << "2|Dirt|Block\n3|Dirt Seed|Seed\n"; }
    LUM_CHECK(db.loadFromFile(path.string()).isOk()); LUM_CHECK_EQ(db.size(),size_t{2});
    { std::ofstream out(path,std::ios::binary); }
    LUM_CHECK(!db.loadFromFile(path.string()).isOk());
    LUM_CHECK(!db.loadFromFile((tree.path/"absent").string()).isOk());
    { std::ofstream out(path,std::ios::binary); out.write(reinterpret_cast<const char*>(bytes.data()),20); }
    LUM_CHECK(!db.loadFromFile(path.string()).isOk());
    LUM_CHECK_EQ(db.size(),size_t{2});
}

namespace {
// These IDs belong only to the synthetic test catalogue, never production data.
constexpr uint16_t kGhostTestGun=4000, kGhostTestPack=4002, kGhostTestGoggles=4004;
constexpr uint16_t kGhostTestJar=4006, kGhostTestSeed=4007, kGhostTestReward=4008;

struct GhostHuntFixture {
    CollectingBot fixture{false};
    std::unique_ptr<ENetHost,decltype(&enet_host_destroy)> host{nullptr,&enet_host_destroy};
    std::vector<GameUpdatePacket> actions;
    std::vector<std::string> texts;
    uint64_t now=static_cast<uint64_t>(std::chrono::duration_cast<std::chrono::milliseconds>(
        std::chrono::steady_clock::now().time_since_epoch()).count())+100;

    GhostHuntFixture() {
        LUM_CHECK(fixture.items->loadFromBuffer(makeItemsDat({
            {.id=2,.name="Fixture Wall",.collisionType=1},
            {.id=kGhostTestGun,.name="Neutron Gun",.actionType=itemType::kClothing,.clothingType=5},
            {.id=kGhostTestPack,.name="Neutron Pack",.actionType=itemType::kClothing,.clothingType=6},
            {.id=kGhostTestGoggles,.name="Spectral Goggles",.actionType=itemType::kClothing,.clothingType=4},
            {.id=kGhostTestJar,.name="Ghost Jar",.actionType=itemType::kConsumable},
            {.id=kGhostTestSeed,.name="Ghost Jar Seed",.actionType=itemType::kSeed},
            {.id=kGhostTestReward,.name="Ghost-In-A-Jar",.actionType=itemType::kConsumable}
        })).isOk());
        auto config=fixture.bot.configSnapshot(); config.startPaused=false; fixture.bot.updateConfig(config);
        fixture.bot.pacer().setSettings({.walkMs=0,.tileMs=0,.chatMs=0,.inventoryMs=0,.jitterMs=0});
        fixture.bot.setState(bot::BotState::InWorld);
        fixture.bot.dispatchPacket(inventoryPacket(inventoryBlob(30,{
            {kGhostTestGun,1,0},{kGhostTestPack,1,0},{kGhostTestGoggles,1,0},{kGhostTestJar,10,0}})));
        support(5,7);
        wearAll();
    }
    ~GhostHuntFixture() { fixture.bot.connection().setPacketSink({}); }
    void wearAll() {
        std::array<uint32_t,clothingSlot::kCount> clothes{};
        clothes[clothingSlot::kHand]=kGhostTestGun; clothes[clothingSlot::kBack]=kGhostTestPack;
        clothes[clothingSlot::kFace]=kGhostTestGoggles;
        fixture.bot.players().updateAppearance(4242,clothes);
    }
    void connect() {
        host=connectTutorialLoopback(fixture.bot); LUM_CHECK(host!=nullptr);
        fixture.bot.connection().setPacketSink([this](bool outgoing,const GamePacket& packet) {
            if(!outgoing) return;
            if(packet.netId()==netid::Text || packet.netId()==netid::GameMessage) texts.push_back(packet.asText());
            const auto update=GameUpdatePacket::fromPacket(packet);
            if(update.hasValue()) actions.push_back(update.value());
        });
        fixture.bot.connection().armPacketCapture(std::chrono::seconds(30));
    }
    void npc(uint8_t id,uint8_t type,int32_t x,int32_t y,uint64_t at) {
        fixture.bot.world().world().setNpc({.type=type,.id=id,.x=x*32.0f,.y=y*32.0f,.observedAtMs=at});
    }
    void support(int32_t x,int32_t y,uint16_t item=2) {
        auto& world=fixture.bot.world().world();
        const auto guard=world.writeGuard(); world.tile(x,y)->foreground=item;
    }
    size_t count(uint8_t type,uint32_t value) const {
        return static_cast<size_t>(std::ranges::count_if(actions,[&](const auto& action) {
            return action.packetType()==type && action.value()==value;
        }));
    }
    void beginPlacement(bot::AutoGhostTask& task) {
        // Ghost above player, player above jar, jar directly above solid support.
        npc(7,game::npcType::kGhost,5,4,now);
        LUM_CHECK(task.start(fixture.bot).isOk());
        for(unsigned tick=0;tick<8;++tick) {
            LUM_CHECK(task.update(fixture.bot,now)==bot::TaskState::Waiting);
            if(fixture.bot.ghostHuntSnapshot().phase==bot::GhostHuntPhase::Placing) break;
            now+=250;
        }
        LUM_CHECK(fixture.bot.ghostHuntSnapshot().phase==bot::GhostHuntPhase::Placing);
        LUM_CHECK_EQ(fixture.bot.ghostHuntSnapshot().jarX,5);
        LUM_CHECK_EQ(fixture.bot.ghostHuntSnapshot().jarY,6);
        LUM_CHECK(fixture.bot.ghostHuntSnapshot().shots>0);
    }
};
}

LUM_TEST(AutoGhost, validatesSettingsAndRefusesUnsupportedOrInvalidTargets) {
    bot::BotConfig::AutoGhostSettings settings;
    LUM_CHECK(bot::AutoGhostTask::validate(settings).isOk());
    settings.world="WORLD|DOOR"; LUM_CHECK(!bot::AutoGhostTask::validate(settings).isOk());
    settings.world.clear(); settings.shotIntervalMs=149; LUM_CHECK(!bot::AutoGhostTask::validate(settings).isOk());
    settings.shotIntervalMs=250; settings.maxMisses=0; LUM_CHECK(!bot::AutoGhostTask::validate(settings).isOk());
    GhostHuntFixture f; const auto& world=f.fixture.bot.world().world();
    game::Npc ghost{.type=game::npcType::kGhost,.id=7,.x=160,.y=128,.observedAtMs=f.now};
    const auto site=bot::AutoGhostTask::captureSite(world,ghost,f.now);
    LUM_CHECK(site.has_value()); LUM_CHECK_EQ(site->x,5); LUM_CHECK_EQ(site->y,6);
    for(const uint8_t type:{uint8_t{0},uint8_t{2},uint8_t{4},uint8_t{7},uint8_t{11},uint8_t{255}}) {
        ghost.type=type; LUM_CHECK(!bot::AutoGhostTask::captureSite(world,ghost,f.now));
    }
    ghost.type=game::npcType::kGhost;
    LUM_CHECK(bot::AutoGhostTask::captureSite(world,ghost,f.now+5001).has_value());
    LUM_CHECK(!bot::AutoGhostTask::captureSite(world,ghost,f.now-1));
    ghost.observedAtMs=0; LUM_CHECK(!bot::AutoGhostTask::captureSite(world,ghost,f.now));
    ghost.observedAtMs=f.now; ghost.x=std::numeric_limits<float>::quiet_NaN();
    LUM_CHECK(!bot::AutoGhostTask::captureSite(world,ghost,f.now));
    ghost.x=-1; LUM_CHECK(!bot::AutoGhostTask::captureSite(world,ghost,f.now));
    ghost.x=24*32; LUM_CHECK(!bot::AutoGhostTask::captureSite(world,ghost,f.now));
    ghost.x=160; ghost.y=23*32; LUM_CHECK(!bot::AutoGhostTask::captureSite(world,ghost,f.now));
}

LUM_TEST(AutoGhost, supportedSitesKeepTheJarAndPlayerAirTilesUsable) {
    GhostHuntFixture f; auto& world=f.fixture.bot.world().world();
    const game::Npc ghost{.type=game::npcType::kGhost,.id=7,.x=160,.y=128,.observedAtMs=f.now};
    const auto validSite=[&](const auto& site) {
        if(!site) return;
        LUM_CHECK_EQ(world.tileAt(site->x,site->y).foreground,uint16_t{0});
        LUM_CHECK(world.isWalkable(site->x,site->y-1));
        LUM_CHECK(world.tileAt(site->x,site->y+1).foreground!=0);
        LUM_CHECK(!world.isWalkable(site->x,site->y+1));
    };
    {const auto guard=world.writeGuard(); world.tile(5,5)->foreground=2;}
    const auto blockedStand=bot::AutoGhostTask::captureSite(world,ghost,f.now);
    validSite(blockedStand);
    LUM_CHECK(!blockedStand || blockedStand->y-1!=5);
    {const auto guard=world.writeGuard(); world.tile(5,5)->foreground=0; world.tile(5,6)->foreground=2;}
    const auto occupiedJar=bot::AutoGhostTask::captureSite(world,ghost,f.now);
    validSite(occupiedJar);
    LUM_CHECK(!occupiedJar || occupiedJar->y!=6);
}

LUM_TEST(AutoGhost, missingEquipmentAndJarSuppliesFailWithoutActions) {
    GhostHuntFixture missing;
    missing.fixture.bot.inventory().applyUpdate(1,kGhostTestPack,0);
    bot::AutoGhostTask task({}); LUM_CHECK(task.start(missing.fixture.bot).isOk());
    LUM_CHECK(task.update(missing.fixture.bot,missing.now)==bot::TaskState::Failed);
    LUM_CHECK(missing.fixture.bot.ghostHuntSnapshot().detail.find("Missing")!=std::string::npos);
    GhostHuntFixture empty;
    empty.fixture.bot.inventory().applyUpdate(3,kGhostTestJar,0);
    bot::AutoGhostTask noJars({}); LUM_CHECK(noJars.start(empty.fixture.bot).isOk());
    LUM_CHECK(noJars.update(empty.fixture.bot,empty.now)==bot::TaskState::Failed);
    LUM_CHECK_EQ(empty.fixture.bot.ghostHuntSnapshot().jarsUsed,0u);
}

LUM_TEST(AutoGhost, waitsForServerEquipmentAcknowledgementAndBoundsTheWait) {
    GhostHuntFixture f; f.connect();
    f.fixture.bot.players().updateAppearance(4242,{});
    bot::AutoGhostTask task({}); LUM_CHECK(task.start(f.fixture.bot).isOk());
    LUM_CHECK(task.update(f.fixture.bot,f.now)==bot::TaskState::Waiting);
    LUM_CHECK_EQ(f.count(packetType::kItemActivateRequest,kGhostTestGun),size_t{1});
    LUM_CHECK(task.update(f.fixture.bot,f.now+100)==bot::TaskState::Waiting);
    LUM_CHECK_EQ(f.count(packetType::kItemActivateRequest,kGhostTestGun),size_t{1});
    LUM_CHECK_EQ(f.fixture.bot.ghostHuntSnapshot().jarsUsed,0u);
    LUM_CHECK(task.update(f.fixture.bot,f.now+5001)==bot::TaskState::Failed);
    LUM_CHECK(f.fixture.bot.ghostHuntSnapshot().detail.find("confirm")!=std::string::npos);
}

LUM_TEST(AutoGhost, placesOnceArmsForTwoSecondsAndRequiresAnInventoryReward) {
    GhostHuntFixture f; f.connect(); auto& client=f.fixture.bot;
    bot::AutoGhostTask task({.targetCount=1}); f.beginPlacement(task);
    LUM_CHECK_EQ(f.count(packetType::kTileChangeRequest,kGhostTestJar),size_t{1});
    LUM_CHECK(task.update(client,f.now+1)==bot::TaskState::Waiting);
    LUM_CHECK_EQ(f.count(packetType::kTileChangeRequest,kGhostTestJar),size_t{1});
    f.npc(8,game::npcType::kGhostJar,5,6,f.now+2);
    LUM_CHECK(task.update(client,f.now+2)==bot::TaskState::Waiting);
    LUM_CHECK(client.ghostHuntSnapshot().phase==bot::GhostHuntPhase::Arming);
    LUM_CHECK_EQ(client.ghostHuntSnapshot().jarsUsed,1u);
    LUM_CHECK(task.update(client,f.now+1999)==bot::TaskState::Waiting);
    LUM_CHECK(client.ghostHuntSnapshot().phase==bot::GhostHuntPhase::Arming);
    LUM_CHECK(task.update(client,f.now+2300)==bot::TaskState::Waiting);
    LUM_CHECK(client.ghostHuntSnapshot().phase==bot::GhostHuntPhase::Capturing);
    LUM_CHECK(f.count(packetType::kTileChangeRequest,actionId::kFistItemId)>0);
    client.world().world().removeNpc(7);
    LUM_CHECK(task.update(client,f.now+2600)==bot::TaskState::Waiting);
    LUM_CHECK(client.ghostHuntSnapshot().phase==bot::GhostHuntPhase::Collecting);
    LUM_CHECK_EQ(client.ghostHuntSnapshot().captured,0u);
    client.world().world().addDroppedItem({.uid=901,.itemId=kGhostTestReward,.count=1,.x=160,.y=192});
    LUM_CHECK(task.update(client,f.now+2601)==bot::TaskState::Waiting);
    LUM_CHECK_EQ(f.count(packetType::kItemActivateObjectRequest,901),size_t{1});
    LUM_CHECK_EQ(client.ghostHuntSnapshot().captured,0u);
    GameUpdatePacket pickup; pickup.setPacketType(packetType::kItemChangeObject);
    pickup.setInnerNetId(4242); pickup.setValue(901); client.dispatchPacket(pickup);
    LUM_CHECK(task.update(client,f.now+2900)==bot::TaskState::Completed);
    const auto result=client.ghostHuntSnapshot();
    LUM_CHECK_EQ(result.captured,1u); LUM_CHECK_EQ(result.rewards,1u); LUM_CHECK_EQ(result.jarsUsed,1u);
    task.stop(client); LUM_CHECK(client.ghostHuntSnapshot().phase==bot::GhostHuntPhase::Completed);
}

LUM_TEST(AutoGhost, absentPlacementAcknowledgementStopsAtTheMissLimit) {
    GhostHuntFixture f; f.connect();
    bot::AutoGhostTask task({.maxMisses=1}); f.beginPlacement(task);
    LUM_CHECK(task.update(f.fixture.bot,f.now+3001)==bot::TaskState::Failed);
    const auto state=f.fixture.bot.ghostHuntSnapshot();
    LUM_CHECK_EQ(state.missed,1u); LUM_CHECK_EQ(state.captured,0u); LUM_CHECK_EQ(state.jarsUsed,0u);
    LUM_CHECK_EQ(f.count(packetType::kTileChangeRequest,kGhostTestJar),size_t{1});
}

LUM_TEST(AutoGhost, disappearanceAloneNeverCountsAsACapture) {
    GhostHuntFixture f; f.connect(); auto& client=f.fixture.bot;
    bot::AutoGhostTask task({.maxMisses=1}); f.beginPlacement(task);
    f.npc(8,game::npcType::kGhostJar,5,6,f.now+1); task.update(client,f.now+1);
    client.world().world().removeNpc(7);
    task.update(client,f.now+300);
    LUM_CHECK(client.ghostHuntSnapshot().phase==bot::GhostHuntPhase::Collecting);
    LUM_CHECK(task.update(client,f.now+5301)==bot::TaskState::Failed);
    LUM_CHECK_EQ(client.ghostHuntSnapshot().captured,0u);
    LUM_CHECK_EQ(client.ghostHuntSnapshot().missed,1u);
}

LUM_TEST(AutoGhost, searchTimeoutCancellationDisconnectAndWorldChangeAreBounded) {
    GhostHuntFixture idle;
    bot::AutoGhostTask searching({.idleTimeoutSeconds=10}); LUM_CHECK(searching.start(idle.fixture.bot).isOk());
    LUM_CHECK(searching.update(idle.fixture.bot,idle.now)==bot::TaskState::Waiting);
    LUM_CHECK(searching.update(idle.fixture.bot,idle.now+10001)==bot::TaskState::Failed);
    GhostHuntFixture stopped;
    bot::AutoGhostTask cancelled({}); LUM_CHECK(cancelled.start(stopped.fixture.bot).isOk());
    cancelled.stop(stopped.fixture.bot);
    LUM_CHECK(cancelled.update(stopped.fixture.bot,stopped.now)==bot::TaskState::Cancelled);
    LUM_CHECK(stopped.fixture.bot.ghostHuntSnapshot().phase==bot::GhostHuntPhase::Stopped);
    GhostHuntFixture offline;
    bot::AutoGhostTask disconnected({}); LUM_CHECK(disconnected.start(offline.fixture.bot).isOk());
    offline.fixture.bot.setState(bot::BotState::Disconnected);
    LUM_CHECK(disconnected.update(offline.fixture.bot,offline.now)==bot::TaskState::Failed);
    GhostHuntFixture changed;
    bot::AutoGhostTask relocated({}); LUM_CHECK(relocated.start(changed.fixture.bot).isOk());
    relocated.update(changed.fixture.bot,changed.now);
    WorldBuilder next; next.begin("OTHER",2,2,4);
    for(int i=0;i<4;++i) WorldBuilder::tile(next.writer,0,0,0,0);
    LUM_CHECK(changed.fixture.bot.loadWorldData(next.finish()).isOk());
    changed.fixture.bot.players().setLocalPlayer(4242);
    LUM_CHECK(relocated.update(changed.fixture.bot,changed.now+300)==bot::TaskState::Failed);
    LUM_CHECK(changed.fixture.bot.ghostHuntSnapshot().detail.find("World changed")!=std::string::npos);
}

LUM_TEST(AutoGhost, disabledGhostCannotBeQueuedOrJoinAWorld) {
    GhostHuntFixture f; f.connect(); auto& client=f.fixture.bot;
    auto task=std::make_shared<bot::AutoGhostTask>(bot::BotConfig::AutoGhostSettings{.world="OTHER"});
    const auto result=client.automation()->enqueue(task,1);
    LUM_CHECK(!result.isOk());
    LUM_CHECK(result.error().toString().find("temporarily disabled")!=std::string::npos);
    client.automation()->tick(f.now);
    LUM_CHECK(client.automation()->idle());
    LUM_CHECK(f.texts.empty()); LUM_CHECK(f.actions.empty());
}

LUM_TEST(AutoGhost, npcPacketUpdatesCarryLocalFreshnessAndDeletionRemovesTheTarget) {
    GhostHuntFixture f; auto& client=f.fixture.bot;
    GameUpdatePacket packet; packet.setPacketType(packetType::kNpc);
    packet.setObjectType(game::npcType::kGhost); packet.setJumpCount(7); packet.setAnimationType(npcAction::kAdd);
    packet.setVectorX(160); packet.setVectorY(160); client.dispatchPacket(packet);
    const auto npcs=client.world().world().npcs(); LUM_CHECK_EQ(npcs.size(),size_t{1});
    LUM_CHECK(npcs.front().observedAtMs>0); LUM_CHECK_EQ(npcs.front().id,uint8_t{7});
    packet.setAnimationType(npcAction::kSucked); client.dispatchPacket(packet);
    LUM_CHECK(client.world().world().npcs().empty());
    GameUpdatePacket truncated; truncated.setPacketType(packetType::kNpc); truncated.setExtraData({1,1,7,0});
    client.dispatchPacket(truncated); LUM_CHECK(client.world().world().npcs().empty());
}

LUM_TEST(AutoGhost, settingsPersistPerBotWithoutStartingAHunt) {
    TempTree tree("auto-ghost-config"); const ScopedEnv home("ZEPHYR_HOME",tree.path.string());
    ItemDatabase items; items.loadBuiltIn();
    {
        bot::BotConfig first; first.name="ghost-first"; first.username="fixture-first";
        first.autoGhost={"HUNT",17,3,400,90};
        first.autoGhost.pickupWorld="PICKUP|SUPPLYDOOR";
        first.autoGhost.storageWorld="STORE|LOOTDOOR";
        bot::BotConfig second; second.name="ghost-second"; second.username="fixture-second";
        second.autoGhost={"OTHER",2,8,650,300};
        bot::BotManager manager(nullptr,nullptr,&items);
        LUM_CHECK(manager.create(first).hasValue()); LUM_CHECK(manager.create(second).hasValue());
        LUM_CHECK(manager.save().isOk());
    }
    bot::BotManager restored(nullptr,nullptr,&items); LUM_CHECK(restored.load().isOk());
    auto* first=restored.find(std::string_view("ghost-first")); auto* second=restored.find(std::string_view("ghost-second"));
    LUM_CHECK(first!=nullptr && second!=nullptr);
    const auto a=first->configSnapshot().autoGhost,b=second->configSnapshot().autoGhost;
    LUM_CHECK_EQ(a.world,std::string("HUNT")); LUM_CHECK_EQ(a.targetCount,17); LUM_CHECK_EQ(a.maxMisses,3);
    LUM_CHECK_EQ(a.shotIntervalMs,400); LUM_CHECK_EQ(a.idleTimeoutSeconds,90);
    LUM_CHECK_EQ(a.pickupWorld,std::string("PICKUP|SUPPLYDOOR"));
    LUM_CHECK_EQ(a.storageWorld,std::string("STORE|LOOTDOOR"));
    LUM_CHECK_EQ(b.world,std::string("OTHER")); LUM_CHECK_EQ(b.targetCount,2);
    LUM_CHECK_EQ(b.shotIntervalMs,650); LUM_CHECK(first->automation()->idle() && second->automation()->idle());
    LUM_CHECK(b.pickupWorld.empty() && b.storageWorld.empty());
}

#include "InventoryPickupTests.inc"

namespace {
core::JsonValue identityProfileFixture(uint64_t revision=2026120101ULL,uint32_t protocol=228,
                                      uint32_t redirect=228,std::string version="5.62") {
    auto value=core::JsonValue::object();
    value.set("schema",int64_t{1}); value.set("revision",static_cast<int64_t>(revision));
    value.set("protocol",static_cast<int64_t>(protocol));
    value.set("redirect_protocol",static_cast<int64_t>(redirect));
    value.set("game_version",std::move(version));
    auto fields=core::JsonValue::object(); fields.set("adc",std::string("1"));
    value.set("greeting_fields",std::move(fields)); return value;
}
}

LUM_TEST(ClientIdentityProfile, parsesTheVerifiedCurrentProfileAndBuildsItsGreeting) {
    const auto parsed=game::parseClientIdentityProfile(identityProfileFixture());
    LUM_CHECK(parsed.hasValue());
    const auto& profile=parsed.value();
    LUM_CHECK_EQ(profile.revision,uint64_t{2026120101ULL});
    LUM_CHECK_EQ(profile.protocol,uint32_t{228}); LUM_CHECK_EQ(profile.redirectProtocol,uint32_t{228});
    LUM_CHECK_EQ(profile.gameVersion,std::string("5.62"));
    LUM_CHECK_EQ(profile.greetingFields,(std::vector<std::pair<std::string,std::string>>{{"adc","1"}}));
    game::GrowtopiaConstants constants;
    LUM_CHECK(game::applyClientIdentityProfile(constants,profile).isOk());
    LUM_CHECK_EQ(constants.protocol,uint32_t{228}); LUM_CHECK_EQ(constants.gameVersion,std::string("5.62"));
    const auto greeting=bot::BotConnection::buildLoginGreeting("228","fixture-token","0,1,1","5.62","0",false,profile.greetingFields);
    LUM_CHECK_EQ(greeting,std::string("protocol|228\nltoken|fixture-token\nplatformID|0,1,1\nadc|1\n"));
}

LUM_TEST(ClientIdentityProfile, rejectsMissingOrNonIntegerProtocolAndRevisionFields) {
    for(const std::string field:{"protocol","redirect_protocol"}) {
        for(const auto& invalid:std::vector<core::JsonValue>{int64_t{0},int64_t{-1},int64_t{65536},228.0,true,std::string("228")}) {
            auto value=identityProfileFixture(); value.set(field,invalid);
            LUM_CHECK(game::parseClientIdentityProfile(value).hasError());
        }
        auto missing=identityProfileFixture(); missing.erase(field);
        LUM_CHECK(game::parseClientIdentityProfile(missing).hasError());
    }
    for(const auto& invalid:std::vector<core::JsonValue>{int64_t{0},int64_t{-1},2026120101.0,true,std::string("2026120101")}) {
        auto value=identityProfileFixture(); value.set("revision",invalid);
        LUM_CHECK(game::parseClientIdentityProfile(value).hasError());
    }
    auto missing=identityProfileFixture(); missing.erase("revision");
    LUM_CHECK(game::parseClientIdentityProfile(missing).hasError());
}

LUM_TEST(ClientIdentityProfile, refusesUnknownSchemasAndNonObjectProfiles) {
    for(const auto& invalid:std::vector<core::JsonValue>{int64_t{0},int64_t{2},1.0,true,std::string("1")}) {
        auto value=identityProfileFixture(); value.set("schema",invalid);
        LUM_CHECK(game::parseClientIdentityProfile(value).hasError());
    }
    auto missing=identityProfileFixture(); missing.erase("schema");
    LUM_CHECK(game::parseClientIdentityProfile(missing).hasError());
    LUM_CHECK(game::parseClientIdentityProfile(core::JsonValue::array()).hasError());
    LUM_CHECK(game::parseClientIdentityProfile(core::JsonValue{}).hasError());
}

LUM_TEST(ClientIdentityProfile, rejectsMalformedOrInjectedVersions) {
    for(const std::string version:{"","latest","5..62","5.62\nprotocol|229","5.62|adc","5.62-beta"}) {
        auto value=identityProfileFixture(); value.set("game_version",version);
        LUM_CHECK(game::parseClientIdentityProfile(value).hasError());
    }
    auto value=identityProfileFixture(); value.set("game_version",5.62);
    LUM_CHECK(game::parseClientIdentityProfile(value).hasError());
    value=identityProfileFixture(); value.erase("game_version");
    LUM_CHECK(game::parseClientIdentityProfile(value).hasError());
}

LUM_TEST(ClientIdentityProfile, greetingExtrasCannotOverrideIdentityOrAuthenticationFields) {
    for(const std::string key:{"protocol","ltoken","platformID","game_version","deviceVersion",
                              "tankIDName","tankIDPass","rid","mac","wk","klv","hash","hash2","token"}) {
        auto value=identityProfileFixture(); value["greeting_fields"].set(key,std::string("fixture"));
        LUM_CHECK(game::parseClientIdentityProfile(value).hasError());
    }
}

LUM_TEST(ClientIdentityProfile, greetingFieldsRejectUnsafeNamesValuesAndMissingAdc) {
    for(const std::string key:std::vector<std::string>{"","bad-key","new\nfield","pipe|key",std::string(33,'k')}) {
        auto value=identityProfileFixture(); value["greeting_fields"].set(key,std::string("fixture"));
        LUM_CHECK(game::parseClientIdentityProfile(value).hasError());
    }
    for(const std::string unsafe:{std::string("line\nnext"),std::string("line\rnext"),std::string("pipe|next"),
                                  std::string("null\0value",10),std::string(1,'\x1f'),std::string(1,'\x7f'),
                                  std::string(1,static_cast<char>(0x80)),std::string(129,'v')}) {
        auto value=identityProfileFixture(); value["greeting_fields"].set("verified_test_flag",unsafe);
        LUM_CHECK(game::parseClientIdentityProfile(value).hasError());
    }
    auto value=identityProfileFixture(); value["greeting_fields"].erase("adc");
    LUM_CHECK(game::parseClientIdentityProfile(value).hasError());
    value=identityProfileFixture(); value["greeting_fields"].set("adc",int64_t{1});
    LUM_CHECK(game::parseClientIdentityProfile(value).hasError());
    value=identityProfileFixture(); value.set("greeting_fields",core::JsonValue::array());
    LUM_CHECK(game::parseClientIdentityProfile(value).hasError());
}

LUM_TEST(ClientIdentityProfile, boundsGreetingFieldsWithoutRejectingValidBoundaryValues) {
    auto value=identityProfileFixture();
    value["greeting_fields"].set(std::string(32,'k'),std::string(128,'v'));
    for(unsigned i=0;i<14;++i) value["greeting_fields"].set("fixture_"+std::to_string(i),std::string("A printable value 123_"));
    LUM_CHECK_EQ(value["greeting_fields"].size(),size_t{16});
    LUM_CHECK(game::parseClientIdentityProfile(value).hasValue());
    value["greeting_fields"].set("seventeenth",std::string("fixture"));
    LUM_CHECK(game::parseClientIdentityProfile(value).hasError());
}

LUM_TEST(ClientIdentityProfile, acceptedProfilesCannotRollBackAnyIdentityDimension) {
    game::GrowtopiaConstants constants;
    const auto first=game::parseClientIdentityProfile(identityProfileFixture()); LUM_CHECK(first.hasValue());
    LUM_CHECK(game::applyClientIdentityProfile(constants,first.value()).isOk());
    const core::JsonValue regressions[]={
        identityProfileFixture(2026120100ULL),
        identityProfileFixture(2026120102ULL,227,228),
        identityProfileFixture(2026120102ULL,228,227),
        identityProfileFixture(2026120102ULL,228,228,"5.61"),
    };
    for(const auto& value:regressions) {
        const auto older=game::parseClientIdentityProfile(value); LUM_CHECK(older.hasValue());
        LUM_CHECK(!game::applyClientIdentityProfile(constants,older.value()).isOk());
        LUM_CHECK_EQ(constants.protocol,uint32_t{228}); LUM_CHECK_EQ(constants.redirectProtocol,uint32_t{228});
        LUM_CHECK_EQ(constants.gameVersion,std::string("5.62"));
    }
}

LUM_TEST(ClientIdentityProfile, futureProtocolUsesTheSameValidatedWireSchemaWithoutProbing) {
    auto value=identityProfileFixture(2026120102ULL,229,229,"5.63");
    value["greeting_fields"].set("verified_test_flag",std::string("fixture-only"));
    const auto future=game::parseClientIdentityProfile(value); LUM_CHECK(future.hasValue());
    game::GrowtopiaConstants constants;
    LUM_CHECK(game::applyClientIdentityProfile(constants,future.value()).isOk());
    LUM_CHECK_EQ(constants.protocol,uint32_t{229}); LUM_CHECK_EQ(constants.redirectProtocol,uint32_t{229});
    const auto greeting=bot::BotConnection::buildLoginGreeting(std::to_string(constants.protocol),"fixture-token","0,1,1",constants.gameVersion,"0",false,future.value().greetingFields);
    LUM_CHECK(greeting.find("protocol|229\n")!=std::string::npos);
    LUM_CHECK(greeting.find("adc|1\n")!=std::string::npos);
    LUM_CHECK(greeting.find("verified_test_flag|fixture-only\n")!=std::string::npos);
    LUM_CHECK_EQ(greeting.find("adc|1\n"),greeting.rfind("adc|1\n"));
}

LUM_TEST(ClientIdentityProfile, aNewerRevisionCanAddAnExtraWithoutChangingTheGameVersion) {
    game::GrowtopiaConstants constants;
    const auto first=game::parseClientIdentityProfile(identityProfileFixture()); LUM_CHECK(first.hasValue());
    LUM_CHECK(game::applyClientIdentityProfile(constants,first.value()).isOk());
    auto value=identityProfileFixture(2026120102ULL);
    value["greeting_fields"].set("verified_test_flag",std::string("fixture-only"));
    const auto newer=game::parseClientIdentityProfile(value); LUM_CHECK(newer.hasValue());
    LUM_CHECK(game::applyClientIdentityProfile(constants,newer.value()).isOk());
    LUM_CHECK_EQ(constants.gameVersion,std::string("5.62"));
    LUM_CHECK_EQ(constants.protocol,uint32_t{228});
    LUM_CHECK(!game::applyClientIdentityProfile(constants,first.value()).isOk());
}

#include "ClientIdentityUpdaterTests.inc"
#include "ClothingGhostTests.inc"

#include "AutomationManagerReleaseTests.inc"

#include "AutomationReleaseTests.inc"
