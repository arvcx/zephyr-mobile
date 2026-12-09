// Included at the end of GameTests.cpp, after the shared ENet and item-dialog fixtures.
namespace {
struct ReleaseGeigerFixture {
    CollectingBot fixture{false};
    ActivitySocket socket{fixture.bot};
    bot::AutoGeigerTask task{bot::BotConfig::AutoGeigerSettings{
        .huntWorld="START",.lootWorld="START",.lootItemIds="2242",.rechargeMinutes=1}};
    uint64_t foundAt=0;
    ReleaseGeigerFixture() {
        fixture.bot.pacer().setSettings({.walkMs=0,.tileMs=0,.chatMs=0,.inventoryMs=0,.jitterMs=0});
        fixture.bot.dispatchPacket(inventoryPacket(inventoryBlob(30,{{2204,1,0},{2242,5,0}})));
        LUM_CHECK(fixture.bot.inventory().equip(0,2204).isOk());
        LUM_CHECK(task.start(fixture.bot).isOk());
        task.update(fixture.bot,1000);
        GameUpdatePacket prize; prize.setPacketType(packetType::kSendParticleEffect);
        prize.setAnimationType(114); prize.setVectorX2(3); prize.setVectorY2(114);
        prize.setVectorX(5*32.0f+10); prize.setVectorY(5*32.0f+17);
        fixture.bot.dispatchPacket(prize);
        const auto signal=fixture.bot.lastGeigerSignal(); LUM_CHECK(signal.has_value());
        foundAt=signal->atMs;
        task.update(fixture.bot,foundAt);
        fixture.bot.inventory().applyUpdate(1,2242,15);
        task.update(fixture.bot,foundAt+2500);
        task.update(fixture.bot,foundAt+2501);
        LUM_CHECK(dropRequests()==1);
    }
    ~ReleaseGeigerFixture() {task.stop(fixture.bot);}
    size_t dropRequests() const {
        return static_cast<size_t>(std::ranges::count_if(socket.frames,[](const auto& frame) {
            return frame.starts_with("action|drop\n");
        }));
    }
};
}

LUM_TEST(AutomationRelease, geigerPartialDepositDoesNotCountAsAFullAcknowledgementOrRetryTheDrop) {
    ReleaseGeigerFixture f;
    auto& client=f.fixture.bot;
    client.inventory().applyUpdate(1,2242,14); // One item is not the requested ten.
    LUM_CHECK(f.task.update(client,f.foundAt+6000)==bot::TaskState::Waiting);
    LUM_CHECK_EQ(f.dropRequests(),size_t{1});
    LUM_CHECK(f.task.update(client,f.foundAt+12502)==bot::TaskState::Failed);
    LUM_CHECK_EQ(f.dropRequests(),size_t{1});
    LUM_CHECK_EQ(client.inventory().countOf(2242),14u);
}

LUM_TEST(AutomationRelease, geigerWaitsForALateCompleteDepositAndPreservesTheOldInventory) {
    ReleaseGeigerFixture f; auto& client=f.fixture.bot;
    LUM_CHECK(f.task.update(client,f.foundAt+6000)==bot::TaskState::Waiting);
    LUM_CHECK_EQ(f.dropRequests(),size_t{1});
    client.inventory().applyUpdate(1,2242,5); // The pre-hunt five remain.
    LUM_CHECK(f.task.update(client,f.foundAt+6500)==bot::TaskState::Waiting);
    LUM_CHECK(f.task.update(client,f.foundAt+12502)==bot::TaskState::Waiting);
    LUM_CHECK_EQ(f.dropRequests(),size_t{1});
    LUM_CHECK_EQ(client.inventory().countOf(2242),5u);
    LUM_CHECK(f.task.update(client,f.foundAt+60000)==bot::TaskState::Waiting);
}

LUM_TEST(AutomationRelease, geigerStopCancelsAnUnsentProtectedDropReply) {
    ReleaseGeigerFixture f; auto& client=f.fixture.bot;
    f.task.stop(client);
    client.dispatchPacket(callFunctionPacket(callFunction::kOnDialogRequest,{
        {"embed_data","itemID|2242|"},{"add_text_input","count|Amount|1|3|"},
        {"end_dialog","drop_item|Cancel|OK|"}}));
    client.pacer().reset(0); client.tick(f.foundAt+3000);
    LUM_CHECK(std::ranges::none_of(f.socket.frames,[](const auto& frame) {
        return frame.find("dialog_name|drop_item")!=std::string::npos;
    }));
    LUM_CHECK(f.task.update(client,f.foundAt+3001)==bot::TaskState::Cancelled);
}

LUM_TEST(AutomationRelease, geigerMissingCounterPickupTimesOutWithoutCollectingUnrelatedItems) {
    CollectingBot fixture(false); ActivitySocket socket(fixture.bot);
    fixture.bot.dispatchPacket(inventoryPacket(inventoryBlob(30,{})));
    fixture.bot.world().world().addDroppedItem({.uid=980,.itemId=3,.count=20,.x=160,.y=160});
    bot::AutoGeigerTask task({.huntWorld="START",.pickupWorld="START"});
    LUM_CHECK(task.start(fixture.bot).isOk());
    LUM_CHECK(task.update(fixture.bot,1000)==bot::TaskState::Waiting);
    LUM_CHECK(task.update(fixture.bot,30999)==bot::TaskState::Waiting);
    LUM_CHECK(task.update(fixture.bot,31250)==bot::TaskState::Failed);
    LUM_CHECK(socket.frames.empty());
    LUM_CHECK(fixture.bot.world().world().droppedItem(980).has_value());
    task.stop(fixture.bot);
}
