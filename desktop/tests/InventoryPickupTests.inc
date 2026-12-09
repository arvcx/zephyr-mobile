// Included by GameTests.cpp after its shared loopback/world fixtures.
#include "Bot/DropProtection.hpp"

namespace {
struct MaterialPacketRecorder {
    explicit MaterialPacketRecorder(bot::Bot& value) : client(value) {
        client.connection().setPacketSink([this](bool outgoing,const GamePacket& packet) {
            if(!outgoing) return;
            if(packet.netId()==netid::Text || packet.netId()==netid::GameMessage) texts.push_back(packet.asText());
            else if(const auto update=GameUpdatePacket::fromPacket(packet); update.hasValue()) updates.push_back(update.value());
        });
        client.connection().armPacketCapture(std::chrono::seconds(30));
    }
    ~MaterialPacketRecorder() { client.connection().setPacketSink({}); }
    std::vector<uint32_t> picked() const {
        std::vector<uint32_t> ids;
        for(const auto& packet:updates) if(packet.packetType()==packetType::kItemActivateObjectRequest) ids.push_back(packet.value());
        return ids;
    }
    bot::Bot& client;
    std::vector<std::string> texts;
    std::vector<GameUpdatePacket> updates;
};

void prepareMaterialClient(CollectingBot& fixture,int32_t x=5,int32_t y=5) {
    auto& client=fixture.bot;
    client.dispatchPacket(inventoryPacket(inventoryBlob(30,{})));
    client.setState(bot::BotState::InWorld);
    LUM_CHECK(client.players().updatePosition(4242,x*32.0f,y*32.0f+2,0,0,game::PlayerState::Idle));
    client.pacer().reset(0);
}

void confirmInventoryDrop(bot::Bot& client,uint16_t item) {
    client.dispatchPacket(callFunctionPacket(protocol::callFunction::kOnDialogRequest,{
        {"embed_data","itemID|"+std::to_string(item)+"|"},
        {"add_text_input","count|Amount|1|3|"},
        {"end_dialog","drop_item|Cancel|OK|"}}));
    client.pacer().reset(0);
    client.tick(1000);
}

GameUpdatePacket materialSpawn(uint16_t item,uint8_t amount,float x,float y) {
    GameUpdatePacket packet;
    packet.setPacketType(packetType::kItemChangeObject); packet.setInnerNetId(-1);
    packet.setValue(item); packet.setFloatVariable(static_cast<float>(amount));
    packet.setVectorX(x); packet.setVectorY(y); return packet;
}

class MaterialNamedTask final : public bot::AutomationTask {
public:
    explicit MaterialNamedTask(const char* label) : label_(label) {}
    const char* name() const override { return label_; }
    Status start(bot::Bot&) override { return Status::ok(); }
    bot::TaskState update(bot::Bot&,uint64_t) override { return bot::TaskState::Waiting; }
private:
    const char* label_;
};
}

LUM_TEST(InventoryActions, sliderDropClampsToActualStockAndAnswersTheServerDialog) {
    CollectingBot fixture; prepareMaterialClient(fixture);
    const auto host=connectTutorialLoopback(fixture.bot); if(!host) return;
    MaterialPacketRecorder sent(fixture.bot);
    fixture.bot.inventory().applyUpdate(0,16,90);
    LUM_CHECK(!fixture.bot.dropFromInventory(16,0).isOk());
    LUM_CHECK(!fixture.bot.dropFromInventory(16,201).isOk());
    LUM_CHECK(fixture.bot.dropFromInventory(16,200).isOk());
    confirmInventoryDrop(fixture.bot,16);
    LUM_CHECK(std::ranges::any_of(sent.texts,[](const auto& text) {
        return text=="action|dialog_return\ndialog_name|drop_item\nitemID|16|\ncount|90\n";
    }));
    LUM_CHECK_EQ(fixture.bot.inventory().countOf(16),uint32_t{90});
}

LUM_TEST(InventoryActions, ownDroppedObjectIsSkippedOnlyByItsBotUntilAnotherPlayerTakesIt) {
    CollectingBot fixture; prepareMaterialClient(fixture);
    const auto host=connectTutorialLoopback(fixture.bot); if(!host) return;
    MaterialPacketRecorder sent(fixture.bot);
    fixture.bot.inventory().applyUpdate(0,16,90);
    LUM_CHECK(fixture.bot.dropFromInventory(16,200).isOk()); confirmInventoryDrop(fixture.bot,16);
    fixture.bot.dispatchPacket(materialSpawn(16,90,5*32.0f,5*32.0f));
    auto drops=fixture.bot.world().world().droppedItems(); LUM_CHECK_EQ(drops.size(),size_t{1});
    const auto own=drops[0]; LUM_CHECK(fixture.bot.isProtectedDrop(own));
    LUM_CHECK(!fixture.bot.collectObject(own.x,own.y,own.uid).isOk());
    CollectingBot other; prepareMaterialClient(other);
    LUM_CHECK(!other.bot.isProtectedDrop(own));
    GameUpdatePacket pickup; pickup.setPacketType(packetType::kItemChangeObject);
    pickup.setInnerNetId(999); pickup.setValue(own.uid); fixture.bot.dispatchPacket(pickup);
    LUM_CHECK(!fixture.bot.world().world().droppedItem(own.uid).has_value());
    fixture.bot.dispatchPacket(materialSpawn(16,90,5*32.0f,5*32.0f));
    drops=fixture.bot.world().world().droppedItems(); LUM_CHECK_EQ(drops.size(),size_t{1});
    LUM_CHECK(drops[0].uid!=own.uid); LUM_CHECK(!fixture.bot.isProtectedDrop(drops[0]));
    LUM_CHECK(fixture.bot.collectObject(drops[0].x,drops[0].y,drops[0].uid).isOk());
    LUM_CHECK_EQ(sent.picked(),std::vector<uint32_t>{drops[0].uid});
}

LUM_TEST(InventoryActions, ordinaryAutomationDropsDoNotAcquireTheInventoryOnlyExclusion) {
    CollectingBot fixture; prepareMaterialClient(fixture);
    const auto host=connectTutorialLoopback(fixture.bot); if(!host) return;
    fixture.bot.inventory().applyUpdate(0,16,20);
    LUM_CHECK(fixture.bot.drop(16,10).isOk()); confirmInventoryDrop(fixture.bot,16);
    fixture.bot.dispatchPacket(materialSpawn(16,10,5*32.0f,5*32.0f));
    const auto drops=fixture.bot.world().world().droppedItems(); LUM_CHECK_EQ(drops.size(),size_t{1});
    LUM_CHECK(!fixture.bot.isProtectedDrop(drops[0]));
}

LUM_TEST(InventoryActions, protectionCorrelatesExactQuantityAndMergedStackThenForgetsTheUid) {
    bot::DropProtection protection;
    const game::DroppedItem original{17,16,100,0,160,160};
    protection.expect("START",16,5,5,std::span{&original,1},40);
    LUM_CHECK(!protection.contains("START",original));
    const game::DroppedItem wrongCount{18,16,39,0,160,160};
    LUM_CHECK(!protection.contains("START",wrongCount));
    auto merged=original; merged.count=140;
    LUM_CHECK(!protection.contains("OTHER",merged));
    LUM_CHECK(protection.contains("START",merged));
    protection.forget("START",merged.uid);
    LUM_CHECK(!protection.contains("START",merged));
    merged.uid=19; LUM_CHECK(!protection.contains("START",merged));
    const auto token=protection.expect("START",16,5,5,{},40); protection.cancel(token);
    const game::DroppedItem cancelled{20,16,40,0,160,160};
    LUM_CHECK(!protection.contains("START",cancelled));
}

LUM_TEST(MaterialPickup, stackedJunkNeverProducesAnObjectActivationRequest) {
    CollectingBot fixture; prepareMaterialClient(fixture);
    const auto host=connectTutorialLoopback(fixture.bot); if(!host) return;
    MaterialPacketRecorder sent(fixture.bot);
    fixture.drop(40,4,5,5); fixture.drop(41,3,5,5);
    const uint16_t wanted[]={3}; const auto result=bot::pickupMaterials(fixture.bot,wanted);
    LUM_CHECK(result.hasValue()); LUM_CHECK(result.value()==bot::MaterialPickup::Requested);
    LUM_CHECK_EQ(sent.picked(),std::vector<uint32_t>{41});
    LUM_CHECK(fixture.bot.world().world().droppedItem(40).has_value());
}

LUM_TEST(MaterialPickup, findsDistantMaterialsWithoutADoorAndWalksOnePacedStep) {
    CollectingBot fixture; prepareMaterialClient(fixture);
    const auto host=connectTutorialLoopback(fixture.bot); if(!host) return;
    MaterialPacketRecorder sent(fixture.bot);
    fixture.drop(50,4,5,5); fixture.drop(51,3,15,5);
    const uint16_t wanted[]={3}; const auto result=bot::pickupMaterials(fixture.bot,wanted);
    LUM_CHECK(result.hasValue()); LUM_CHECK(result.value()==bot::MaterialPickup::Moving);
    LUM_CHECK(sent.picked().empty());
    const auto* player=fixture.bot.localPlayer(); LUM_CHECK(player!=nullptr);
    LUM_CHECK_EQ(player->x,6); LUM_CHECK_EQ(player->y,5);
    const auto moves=std::ranges::count_if(sent.updates,[](const auto& update){return update.packetType()==packetType::kState;});
    LUM_CHECK_EQ(moves,1);
}

LUM_TEST(MaterialPickup, rejectsAnUnreachableNearStackAndFindsTheReachableFarOne) {
    CollectingBot fixture;
    LUM_CHECK(fixture.items->loadFromBuffer(makeItemsDat({
        {.id=12,.name="Fixture solid stone",.collisionType=1},
    })).isOk());
    WorldBuilder world; world.begin("START",24,24,24*24);
    for(int32_t y=0;y<24;++y) for(int32_t x=0;x<24;++x)
        WorldBuilder::tile(world.writer,(x>=9&&x<=11&&y>=9&&y<=11)?12:0,0,0,0);
    LUM_CHECK(fixture.bot.loadWorldData(world.finish()).isOk()); fixture.bot.players().setLocalPlayer(4242);
    prepareMaterialClient(fixture,8,8);
    LUM_CHECK(!fixture.bot.world().world().isWalkable(10,10));
    LUM_CHECK(!fixture.bot.world().world().isWalkable(9,10));
    const auto host=connectTutorialLoopback(fixture.bot); if(!host) return;
    MaterialPacketRecorder sent(fixture.bot);
    fixture.drop(60,3,10,10); fixture.drop(61,3,18,8);
    const uint16_t wanted[]={3}; const auto result=bot::pickupMaterials(fixture.bot,wanted);
    LUM_CHECK(result.hasValue()); LUM_CHECK(result.value()==bot::MaterialPickup::Moving);
    LUM_CHECK(sent.picked().empty());
    for(unsigned step=0;step<40 && sent.picked().empty();++step) {
        const auto progress=bot::pickupMaterials(fixture.bot,wanted);
        LUM_CHECK(progress.hasValue());
    }
    LUM_CHECK_EQ(sent.picked(),std::vector<uint32_t>{61});
}

LUM_TEST(MaterialPickup, protectedStacksAndFullItemStacksAreNotSelected) {
    CollectingBot fixture; prepareMaterialClient(fixture);
    auto fleet=std::make_shared<bot::FleetState>(); fixture.bot.setFleet(fleet);
    fleet->expectProtectedDrop("START",3,5,5,{});
    fixture.drop(70,3,5,5);
    const uint16_t wanted[]={3}; auto result=bot::pickupMaterials(fixture.bot,wanted);
    LUM_CHECK(result.hasValue()); LUM_CHECK(result.value()==bot::MaterialPickup::Waiting);
    fleet->forgetProtectedDrop("START",70);
    fixture.bot.inventory().applyUpdate(0,3,200);
    result=bot::pickupMaterials(fixture.bot,wanted);
    LUM_CHECK(result.hasValue()); LUM_CHECK(result.value()==bot::MaterialPickup::Waiting);
}

LUM_TEST(MaterialPickup, respectsActualServerBackpackCapacityBeforeRequestingANewItem) {
    CollectingBot fixture; prepareMaterialClient(fixture);
    for(size_t slot=0;slot<30;++slot) fixture.bot.inventory().applyUpdate(slot,static_cast<uint16_t>(1000+slot),1);
    const auto host=connectTutorialLoopback(fixture.bot); if(!host) return;
    MaterialPacketRecorder sent(fixture.bot);
    fixture.drop(80,3,5,5);
    const uint16_t wanted[]={3}; const auto result=bot::pickupMaterials(fixture.bot,wanted);
    LUM_CHECK(result.hasValue()); LUM_CHECK(result.value()==bot::MaterialPickup::Waiting);
    LUM_CHECK(sent.picked().empty());
}

LUM_TEST(MaterialPickup, storageAndHuntingTasksOwnCollectionUntilTheyAreCancelled) {
    CollectingBot fixture; prepareMaterialClient(fixture);
    for(const char* name:{"auto-geiger","plant-harvest","auto-cook","auto-fish","factory","farm rotation"}) {
        LUM_CHECK(fixture.bot.automation()->enqueue(std::make_shared<MaterialNamedTask>(name),1).isOk());
        LUM_CHECK(fixture.bot.automationOwnsCollection());
        fixture.bot.automation()->cancelAll(); LUM_CHECK(!fixture.bot.automationOwnsCollection());
    }
    // A held-out activity never takes ownership of the collector.
    const auto disabled=fixture.bot.automation()->enqueue(std::make_shared<MaterialNamedTask>("auto-ghost"),1);
    LUM_CHECK(!disabled.isOk()); LUM_CHECK(fixture.bot.automation()->idle());
    LUM_CHECK(!fixture.bot.automationOwnsCollection());
    fixture.bot.setWorldSetupSupplyFilter(true); LUM_CHECK(fixture.bot.automationOwnsCollection());
    fixture.bot.setWorldSetupSupplyFilter(false); LUM_CHECK(!fixture.bot.automationOwnsCollection());
}
