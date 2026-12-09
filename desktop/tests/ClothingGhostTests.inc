// Included by GameTests.cpp after GhostHuntFixture and variantCallFunction.
namespace {
GameUpdatePacket retailClothingPacket(int32_t netId,Vec3 first,Vec3 second,Vec3 third,
                                      uint32_t skin=2190853119u) {
    // The vector/uint32/vector shape is from trace-20261030-145534.log:300.
    // Nonzero clothing IDs in these tests are synthetic fixture data.
    auto packet=variantCallFunction(callFunction::kOnSetClothing,
        {Variant(first),Variant(second),Variant(third),Variant(skin),Variant(Vec3{})});
    packet.setInnerNetId(netId);
    return packet;
}

void dispatchGhostEquipmentAck(bot::Bot& client,int32_t netId,bool gun,bool pack,bool goggles) {
    client.dispatchPacket(retailClothingPacket(netId,{},
        {0,goggles?static_cast<float>(kGhostTestGoggles):0.0f,gun?static_cast<float>(kGhostTestGun):0.0f},
        {pack?static_cast<float>(kGhostTestPack):0.0f,0,0}));
}
}

LUM_TEST(ClothingGhost, retailVectorsSetTheNineStandardSlotsAndUnsignedSkin) {
    GhostHuntFixture f;
    auto& client=f.fixture.bot;
    client.dispatchPacket(retailClothingPacket(4242,{101,102,103},{104,105,106},{107,108,109}));
    const auto* player=client.localPlayer(); LUM_CHECK(player!=nullptr);
    for(size_t slot=0;slot<9;++slot) LUM_CHECK_EQ(player->clothing[slot],static_cast<uint32_t>(101+slot));
    LUM_CHECK_EQ(player->skinColor,2190853119u);
    // Zero is a real unequip value; valid updates must clear the named slots.
    client.dispatchPacket(retailClothingPacket(4242,{0,0,0},{0,0,0},{0,0,0},0xFFEEDDCCu));
    for(size_t slot=0;slot<9;++slot) LUM_CHECK_EQ(client.localPlayer()->clothing[slot],0u);
    LUM_CHECK_EQ(client.localPlayer()->skinColor,0xFFEEDDCCu);
}

LUM_TEST(ClothingGhost, headerNetIdKeepsRemoteAppearanceSeparateFromTheLocalBot) {
    GhostHuntFixture f;
    auto& client=f.fixture.bot;
    const auto localBefore=client.localPlayer()->clothing;
    const auto skinBefore=client.localPlayer()->skinColor;
    game::Player remote; remote.netId=7070; remote.name="Fixture remote";
    client.players().add(remote);
    client.dispatchPacket(retailClothingPacket(7070,{201,202,203},{204,205,206},{207,208,209},0x12345678u));
    const auto* other=client.players().find(7070); LUM_CHECK(other!=nullptr);
    for(size_t slot=0;slot<9;++slot) LUM_CHECK_EQ(other->clothing[slot],static_cast<uint32_t>(201+slot));
    LUM_CHECK_EQ(other->skinColor,0x12345678u);
    LUM_CHECK(client.localPlayer()->clothing==localBefore);
    LUM_CHECK_EQ(client.localPlayer()->skinColor,skinBefore);
    const auto population=client.players().size();
    client.dispatchPacket(retailClothingPacket(9090,{1,2,3},{4,5,6},{7,8,9}));
    LUM_CHECK_EQ(client.players().size(),population);
    LUM_CHECK(client.players().find(9090)==nullptr);
    LUM_CHECK(client.localPlayer()->clothing==localBefore);
}

LUM_TEST(ClothingGhost, malformedVectorPacketsNeverPartiallyEraseTheKnownAppearance) {
    GhostHuntFixture f;
    auto& client=f.fixture.bot;
    client.dispatchPacket(retailClothingPacket(4242,{101,102,103},{104,105,106},{107,108,109}));
    const auto before=client.localPlayer()->clothing;
    const auto skin=client.localPlayer()->skinColor;
    const auto preserves=[&](GameUpdatePacket packet) {
        packet.setInnerNetId(4242); client.dispatchPacket(packet);
        LUM_CHECK(client.localPlayer()->clothing==before);
        LUM_CHECK_EQ(client.localPlayer()->skinColor,skin);
    };
    preserves(variantCallFunction(callFunction::kOnSetClothing,{}));
    preserves(variantCallFunction(callFunction::kOnSetClothing,{Variant(Vec3{1,2,3}),Variant(Vec3{4,5,6})}));
    preserves(variantCallFunction(callFunction::kOnSetClothing,
        {Variant("wrong vector type"),Variant(Vec3{4,5,6}),Variant(Vec3{7,8,9}),Variant(uint32_t{0})}));
    preserves(variantCallFunction(callFunction::kOnSetClothing,
        {Variant(Vec3{1,2,3}),Variant(Vec2{4,5}),Variant(Vec3{7,8,9}),Variant(uint32_t{0}),Variant(Vec3{})}));
    preserves(variantCallFunction(callFunction::kOnSetClothing,
        {Variant(Vec3{1,2,3}),Variant(Vec3{4,5,6}),Variant(Vec3{7,8,9}),Variant("invalid skin"),Variant(Vec3{})}));
    for(float invalid:{-1.0f,1.5f,65536.0f,std::numeric_limits<float>::quiet_NaN(),std::numeric_limits<float>::infinity()})
        preserves(retailClothingPacket(4242,{1,2,invalid},{4,5,6},{7,8,9}));
    auto truncated=retailClothingPacket(4242,{1,2,3},{4,5,6},{7,8,9});
    auto bytes=truncated.extraData(); bytes.resize(bytes.size()-7); truncated.setExtraData(std::move(bytes));
    preserves(std::move(truncated));
}

LUM_TEST(ClothingGhost, actualServerEquipmentPacketsUnlockGhostPreflightAndChasing) {
    GhostHuntFixture f;
    f.connect();
    auto& client=f.fixture.bot;
    // Start with the same unequipped server state a real session reports.
    client.dispatchPacket(retailClothingPacket(4242,{},{},{}));
    bot::AutoGhostTask task({.targetCount=1});
    LUM_CHECK(task.start(client).isOk());
    LUM_CHECK(task.update(client,f.now)==bot::TaskState::Waiting);
    LUM_CHECK_EQ(f.count(packetType::kItemActivateRequest,kGhostTestGun),size_t{1});
    LUM_CHECK_EQ(client.localPlayer()->clothing[clothingSlot::kHand],0u);
    LUM_CHECK(task.update(client,f.now+1)==bot::TaskState::Waiting);
    LUM_CHECK_EQ(f.count(packetType::kItemActivateRequest,kGhostTestGun),size_t{1});
    LUM_CHECK_EQ(f.count(packetType::kItemActivateRequest,kGhostTestPack),size_t{0});

    dispatchGhostEquipmentAck(client,4242,true,false,false);
    LUM_CHECK(task.update(client,f.now+2)==bot::TaskState::Waiting);
    LUM_CHECK_EQ(f.count(packetType::kItemActivateRequest,kGhostTestPack),size_t{1});
    LUM_CHECK_EQ(client.localPlayer()->clothing[clothingSlot::kBack],0u);
    game::Player remote; remote.netId=7070; client.players().add(remote);
    dispatchGhostEquipmentAck(client,7070,true,true,true);
    LUM_CHECK(task.update(client,f.now+3)==bot::TaskState::Waiting);
    LUM_CHECK_EQ(f.count(packetType::kItemActivateRequest,kGhostTestGoggles),size_t{0});

    dispatchGhostEquipmentAck(client,4242,true,true,false);
    LUM_CHECK_EQ(f.count(packetType::kItemActivateRequest,kGhostTestGoggles),size_t{0});
    f.support(8,7);
    f.npc(7,game::npcType::kGhost,8,4,f.now+5);
    for(uint64_t offset=5;offset<=2005;offset+=250) {
        LUM_CHECK(task.update(client,f.now+offset)==bot::TaskState::Waiting);
        if(client.ghostHuntSnapshot().phase==bot::GhostHuntPhase::Placing) break;
    }
    LUM_CHECK_EQ(client.localPlayer()->x,8); LUM_CHECK_EQ(client.localPlayer()->y,5);
    const auto state=client.ghostHuntSnapshot();
    LUM_CHECK(state.phase==bot::GhostHuntPhase::Placing);
    LUM_CHECK_EQ(state.jarX,8); LUM_CHECK_EQ(state.jarY,6);
    LUM_CHECK_EQ(f.count(packetType::kTileChangeRequest,kGhostTestJar),size_t{1});
    LUM_CHECK_EQ(state.captured,0u);
    task.stop(client);
}

LUM_TEST(ClothingGhost, onlyGunPackAndJarsAreRequiredEvenWithoutRewardOrGoggleDefinitions) {
    GhostHuntFixture f;
    LUM_CHECK(f.fixture.items->loadFromBuffer(makeItemsDat({
        {.id=kGhostTestGun,.name="Neutron Gun",.actionType=itemType::kClothing,.clothingType=5},
        {.id=kGhostTestPack,.name="Neutron Pack",.actionType=itemType::kClothing,.clothingType=6},
        {.id=kGhostTestJar,.name="Ghost Jar",.actionType=itemType::kConsumable}
    })).isOk());
    auto& client=f.fixture.bot;
    client.inventory().applyUpdate(2,kGhostTestGoggles,0);
    dispatchGhostEquipmentAck(client,4242,true,true,false);
    bot::AutoGhostTask task({});
    LUM_CHECK(task.start(client).isOk());
    LUM_CHECK(task.update(client,f.now)==bot::TaskState::Waiting);
    LUM_CHECK(client.ghostHuntSnapshot().phase==bot::GhostHuntPhase::Searching);
    LUM_CHECK_EQ(client.ghostHuntSnapshot().captured,0u);
}

LUM_TEST(ClothingGhost, backpackFreeSlotThresholdDoesNotBlockStartingTheHunt) {
    GhostHuntFixture f;
    auto& client=f.fixture.bot;
    for(size_t slot=0;slot<30;++slot)
        if(client.inventory().itemAt(slot)==game::kEmptySlot) client.inventory().applyUpdate(slot,16,1);
    LUM_CHECK_EQ(client.inventory().usedSlots(),size_t{30});
    bot::AutoGhostTask task({});
    LUM_CHECK(task.start(client).isOk());
    LUM_CHECK(task.update(client,f.now)==bot::TaskState::Waiting);
    LUM_CHECK(client.ghostHuntSnapshot().phase==bot::GhostHuntPhase::Searching);
}

LUM_TEST(ClothingGhost, npcPositionSnapshotInterpolatesPixelsPerSecondAndClampsAtTheTarget) {
    game::Npc npc{.type=game::npcType::kGhost,.id=7,.x=32,.y=64,.destX=128,.destY=192,
                  .variant=80,.observedAtMs=1000};
    const auto start=npc.positionAt(1000), halfway=npc.positionAt(2000), end=npc.positionAt(3000);
    LUM_CHECK(start && halfway && end);
    LUM_CHECK_NEAR(start->first,32.0f,0.001f); LUM_CHECK_NEAR(start->second,64.0f,0.001f);
    LUM_CHECK_NEAR(halfway->first,80.0f,0.001f); LUM_CHECK_NEAR(halfway->second,128.0f,0.001f);
    LUM_CHECK_NEAR(end->first,128.0f,0.001f); LUM_CHECK_NEAR(end->second,192.0f,0.001f);
    const auto later=npc.positionAt(60000); LUM_CHECK(later);
    LUM_CHECK_NEAR(later->first,128.0f,0.001f); LUM_CHECK_NEAR(later->second,192.0f,0.001f);
    LUM_CHECK_EQ(npc.x,32.0f); LUM_CHECK_EQ(npc.y,64.0f); // Reading never advances the stored anchor.
    LUM_CHECK(!npc.positionAt(999));
    npc.variant=0;
    const auto stationary=npc.positionAt(60000); LUM_CHECK(stationary);
    LUM_CHECK_NEAR(stationary->first,32.0f,0.001f); LUM_CHECK_NEAR(stationary->second,64.0f,0.001f);
    for(const float invalid:{-1.0f,std::numeric_limits<float>::quiet_NaN(),std::numeric_limits<float>::infinity()}) {
        auto bad=npc; bad.variant=invalid; LUM_CHECK(!bad.positionAt(2000));
    }
    auto bad=npc; bad.destX=std::numeric_limits<float>::quiet_NaN(); LUM_CHECK(!bad.positionAt(2000));
    bad=npc; bad.x=std::numeric_limits<float>::infinity(); LUM_CHECK(!bad.positionAt(2000));
}

LUM_TEST(ClothingGhost, npcMovePreservesTypeAndInterpolatedOriginWhenItsSpeedFieldIsZero) {
    GhostHuntFixture f; auto& world=f.fixture.bot.world().world();
    world.setNpc({.type=game::npcType::kGhost,.id=7,.x=0,.y=0,.destX=320,.destY=0,
                  .variant=32,.observedAtMs=1000});
    world.moveNpc(7,320,320,10,-11,0,6000);
    const auto npcs=world.npcs(); LUM_CHECK_EQ(npcs.size(),size_t{1});
    const auto& moved=npcs.front();
    LUM_CHECK_EQ(moved.type,game::npcType::kGhost);
    LUM_CHECK_NEAR(moved.x,160.0f,0.001f); LUM_CHECK_NEAR(moved.y,0.0f,0.001f);
    LUM_CHECK_EQ(moved.destX,320.0f); LUM_CHECK_EQ(moved.destY,320.0f);
    LUM_CHECK_EQ(moved.variant,32.0f); LUM_CHECK_EQ(moved.observedAtMs,uint64_t{6000});
    LUM_CHECK_EQ(moved.unk1,10); LUM_CHECK_EQ(moved.unk2,-11);
    const auto later=moved.positionAt(7000); LUM_CHECK(later);
    LUM_CHECK_NEAR(later->first,160.0f+32.0f/std::sqrt(5.0f),0.001f);
    LUM_CHECK_NEAR(later->second,64.0f/std::sqrt(5.0f),0.001f);
    world.moveNpc(250,0,0,0,0,32,7000);
    LUM_CHECK_EQ(world.npcs().size(),size_t{1});
}

LUM_TEST(ClothingGhost, npcAddReadsSpeedAtOffsetFortyRatherThanTheUnrelatedFloatVariable) {
    GhostHuntFixture f; auto& client=f.fixture.bot;
    GameUpdatePacket add; add.setPacketType(packetType::kNpc); add.setAnimationType(npcAction::kAdd);
    add.setObjectType(game::npcType::kGhost); add.setJumpCount(7);
    add.setVectorX(96); add.setVectorY(128); add.setVectorX2(192); add.setVectorY2(256);
    add.setFloatVariable(9999); add.setParticleRotation(64); add.setIntX(123); add.setIntY(-456);
    const auto decoded=GameUpdatePacket::fromPacket(add.toPacket()); LUM_CHECK(decoded.hasValue());
    client.dispatchPacket(decoded.value());
    const auto npcs=client.world().world().npcs(); LUM_CHECK_EQ(npcs.size(),size_t{1});
    const auto& npc=npcs.front();
    LUM_CHECK_EQ(npc.variant,64.0f); LUM_CHECK_EQ(npc.unk1,123); LUM_CHECK_EQ(npc.unk2,-456);
    LUM_CHECK_EQ(npc.type,game::npcType::kGhost); LUM_CHECK_EQ(npc.x,96.0f); LUM_CHECK_EQ(npc.destY,256.0f);

    GameUpdatePacket move; move.setPacketType(packetType::kNpc); move.setAnimationType(npcAction::kMoveTo);
    move.setObjectType(0); move.setJumpCount(7); move.setVectorX(0); move.setVectorY(0);
    move.setVectorX2(320); move.setVectorY2(320); move.setParticleRotation(0);
    client.dispatchPacket(move);
    const auto moved=client.world().world().npcs(); LUM_CHECK_EQ(moved.size(),size_t{1});
    LUM_CHECK_EQ(moved.front().type,game::npcType::kGhost);
    LUM_CHECK(moved.front().x>=96.0f && moved.front().y>=128.0f);
    LUM_CHECK_EQ(moved.front().variant,64.0f);
    LUM_CHECK_EQ(moved.front().destX,320.0f); LUM_CHECK_EQ(moved.front().destY,320.0f);
}

LUM_TEST(ClothingGhost, bulkNpcStateKeepsIntegerParametersAndTheFloatSpeed) {
    GhostHuntFixture f;
    ByteWriter data; data.writeU8(1); data.writeU8(game::npcType::kGhost); data.writeU8(9);
    data.writeF32(96); data.writeF32(128); data.writeF32(192); data.writeF32(256);
    data.writeI32(123456); data.writeI32(-234); data.writeF32(48);
    GameUpdatePacket packet; packet.setPacketType(packetType::kNpc);
    packet.setAnimationType(npcAction::kFullState); packet.setExtraData(data.take());
    f.fixture.bot.dispatchPacket(packet);
    const auto npcs=f.fixture.bot.world().world().npcs(); LUM_CHECK_EQ(npcs.size(),size_t{1});
    const auto& npc=npcs.front();
    LUM_CHECK_EQ(npc.id,uint8_t{9}); LUM_CHECK_EQ(npc.unk1,123456); LUM_CHECK_EQ(npc.unk2,-234);
    LUM_CHECK_EQ(npc.variant,48.0f);
    const auto estimate=npc.positionAt(npc.observedAtMs+1000); LUM_CHECK(estimate);
    LUM_CHECK_NEAR(estimate->first,124.8f,0.001f); LUM_CHECK_NEAR(estimate->second,166.4f,0.001f);
}

LUM_TEST(ClothingGhost, anUnchangedGhostStillReceivesShotsAfterFiveSecondsWhileTheJarIsActive) {
    GhostHuntFixture f; f.connect(); auto& client=f.fixture.bot;
    bot::AutoGhostTask task({.targetCount=1}); f.beginPlacement(task);
    f.npc(8,game::npcType::kGhostJar,5,6,f.now+1);
    LUM_CHECK(task.update(client,f.now+1)==bot::TaskState::Waiting);
    const auto before=client.ghostHuntSnapshot().shots;
    LUM_CHECK(before>0);
    LUM_CHECK(task.update(client,f.now+5002)==bot::TaskState::Waiting);
    const auto state=client.ghostHuntSnapshot();
    LUM_CHECK(state.phase==bot::GhostHuntPhase::Capturing);
    LUM_CHECK(state.shots>before); LUM_CHECK_EQ(state.jarsUsed,1u); LUM_CHECK_EQ(state.captured,0u);
    task.stop(client);
}

LUM_TEST(ClothingGhost, aGhostInOpenAirNeverGetsAnUnsupportedJar) {
    GhostHuntFixture f; f.connect(); auto& client=f.fixture.bot;
    f.support(5,7,0);
    f.npc(7,game::npcType::kGhost,5,4,f.now);
    LUM_CHECK(!bot::AutoGhostTask::captureSite(client.world().world(),client.world().world().npcs().front(),f.now));
    bot::AutoGhostTask task({.idleTimeoutSeconds=10}); LUM_CHECK(task.start(client).isOk());
    LUM_CHECK(task.update(client,f.now)==bot::TaskState::Waiting);
    LUM_CHECK_EQ(f.count(packetType::kTileChangeRequest,kGhostTestJar),size_t{0});
    LUM_CHECK_EQ(client.ghostHuntSnapshot().jarsUsed,0u);
    task.stop(client);
}

LUM_TEST(ClothingGhost, lureShotsPrecedeTheJarAndThePlayerStandsBetweenGhostAndJar) {
    GhostHuntFixture f; f.connect(); auto& client=f.fixture.bot;
    f.npc(7,game::npcType::kGhost,5,4,f.now);
    bot::AutoGhostTask task({.targetCount=1}); LUM_CHECK(task.start(client).isOk());
    LUM_CHECK(task.update(client,f.now)==bot::TaskState::Waiting);
    LUM_CHECK(client.ghostHuntSnapshot().shots>0);
    LUM_CHECK_EQ(f.count(packetType::kTileChangeRequest,kGhostTestJar),size_t{0});
    for(uint64_t offset=250;offset<=2000;offset+=250) {
        LUM_CHECK(task.update(client,f.now+offset)==bot::TaskState::Waiting);
        if(client.ghostHuntSnapshot().phase==bot::GhostHuntPhase::Placing) break;
    }
    const auto state=client.ghostHuntSnapshot(); LUM_CHECK(state.phase==bot::GhostHuntPhase::Placing);
    LUM_CHECK_EQ(client.localPlayer()->x,state.jarX); LUM_CHECK_EQ(client.localPlayer()->y,state.jarY-1);
    LUM_CHECK_EQ(state.jarX,5); LUM_CHECK_EQ(state.jarY,6);
    LUM_CHECK(client.world().world().tileAt(state.jarX,state.jarY+1).foreground!=0);
    const auto firstShot=std::ranges::find_if(f.actions,[](const auto& action) {
        return action.packetType()==packetType::kTileChangeRequest && action.value()==actionId::kFistItemId;
    });
    const auto firstJar=std::ranges::find_if(f.actions,[](const auto& action) {
        return action.packetType()==packetType::kTileChangeRequest && action.value()==kGhostTestJar;
    });
    LUM_CHECK(firstShot!=f.actions.end() && firstJar!=f.actions.end() && firstShot<firstJar);
    task.stop(client);
}

LUM_TEST(ClothingGhost, distantGhostDoesNotSpendAJarBeforeBeingLuredIntoRange) {
    GhostHuntFixture f; f.connect(); auto& client=f.fixture.bot;
    f.npc(7,game::npcType::kGhost,5,0,f.now);
    bot::AutoGhostTask task({}); LUM_CHECK(task.start(client).isOk());
    for(uint64_t offset=0;offset<=1000;offset+=250)
        LUM_CHECK(task.update(client,f.now+offset)==bot::TaskState::Waiting);
    LUM_CHECK_EQ(f.count(packetType::kTileChangeRequest,kGhostTestJar),size_t{0});
    LUM_CHECK_EQ(client.ghostHuntSnapshot().jarsUsed,0u);
    task.stop(client);
}

LUM_TEST(ClothingGhost, movingGhostIsRetargetedWhileShotsContinue) {
    GhostHuntFixture f; f.connect(); auto& client=f.fixture.bot;
    f.support(8,7);
    f.npc(7,game::npcType::kGhost,5,4,f.now);
    bot::AutoGhostTask task({}); LUM_CHECK(task.start(client).isOk());
    LUM_CHECK(task.update(client,f.now)==bot::TaskState::Waiting);
    const auto shots=client.ghostHuntSnapshot().shots;
    LUM_CHECK(shots>0);
    LUM_CHECK_EQ(f.count(packetType::kTileChangeRequest,kGhostTestJar),size_t{0});
    f.npc(7,game::npcType::kGhost,8,4,f.now+250);
    for(uint64_t offset=250;offset<=2250;offset+=250) {
        LUM_CHECK(task.update(client,f.now+offset)==bot::TaskState::Waiting);
        if(client.ghostHuntSnapshot().phase==bot::GhostHuntPhase::Placing) break;
    }
    const auto state=client.ghostHuntSnapshot(); LUM_CHECK(state.phase==bot::GhostHuntPhase::Placing);
    LUM_CHECK_EQ(state.jarX,8); LUM_CHECK_EQ(state.jarY,6); LUM_CHECK(state.shots>shots);
    LUM_CHECK(std::ranges::any_of(f.actions,[](const auto& action) {
        return action.packetType()==packetType::kTileChangeRequest && action.value()==actionId::kFistItemId &&
               action.intX()==8 && action.intY()==4;
    }));
    task.stop(client);
}

LUM_TEST(ClothingGhost, pendingPlacementKeepsFiringWithoutSendingAnotherJar) {
    GhostHuntFixture f; f.connect(); auto& client=f.fixture.bot;
    bot::AutoGhostTask task({.maxMisses=1}); f.beginPlacement(task);
    const auto before=client.ghostHuntSnapshot().shots;
    LUM_CHECK(task.update(client,f.now+500)==bot::TaskState::Waiting);
    LUM_CHECK(client.ghostHuntSnapshot().phase==bot::GhostHuntPhase::Placing);
    LUM_CHECK(client.ghostHuntSnapshot().shots>before);
    LUM_CHECK_EQ(f.count(packetType::kTileChangeRequest,kGhostTestJar),size_t{1});
    LUM_CHECK(task.update(client,f.now+3001)==bot::TaskState::Failed);
    LUM_CHECK_EQ(f.count(packetType::kTileChangeRequest,kGhostTestJar),size_t{1});
}

LUM_TEST(ClothingGhost, escapedGhostExpiresWithoutChasingAwayFromTheArmedJar) {
    GhostHuntFixture f; f.connect(); auto& client=f.fixture.bot;
    bot::AutoGhostTask task({.maxMisses=1}); f.beginPlacement(task);
    f.npc(8,game::npcType::kGhostJar,5,6,f.now+1);
    LUM_CHECK(task.update(client,f.now+1)==bot::TaskState::Waiting);
    f.npc(7,game::npcType::kGhost,20,4,f.now+500);
    LUM_CHECK(task.update(client,f.now+500)==bot::TaskState::Waiting);
    LUM_CHECK_EQ(client.localPlayer()->x,5); LUM_CHECK_EQ(client.localPlayer()->y,5);
    LUM_CHECK_EQ(f.count(packetType::kTileChangeRequest,kGhostTestJar),size_t{1});
    LUM_CHECK(task.update(client,f.now+7002)==bot::TaskState::Waiting);
    LUM_CHECK(client.ghostHuntSnapshot().phase==bot::GhostHuntPhase::Collecting);
    LUM_CHECK(task.update(client,f.now+12500)==bot::TaskState::Failed);
    LUM_CHECK_EQ(client.ghostHuntSnapshot().captured,0u);
    LUM_CHECK_EQ(f.count(packetType::kTileChangeRequest,kGhostTestJar),size_t{1});
}

LUM_TEST(ClothingGhost, losingTheSupportWhileLuringNeverPlacesAJarIntoEmptySpace) {
    GhostHuntFixture f; f.connect(); auto& client=f.fixture.bot;
    f.npc(7,game::npcType::kGhost,5,4,f.now);
    bot::AutoGhostTask task({.idleTimeoutSeconds=10}); LUM_CHECK(task.start(client).isOk());
    LUM_CHECK(task.update(client,f.now)==bot::TaskState::Waiting);
    LUM_CHECK(client.ghostHuntSnapshot().shots>0);
    f.support(5,7,0);
    auto result=bot::TaskState::Waiting;
    for(uint64_t offset=250;offset<=20000;offset+=250) {
        result=task.update(client,f.now+offset);
        if(bot::isTerminal(result)) break;
    }
    LUM_CHECK(result==bot::TaskState::Failed);
    LUM_CHECK_EQ(f.count(packetType::kTileChangeRequest,kGhostTestJar),size_t{0});
    LUM_CHECK_EQ(client.ghostHuntSnapshot().jarsUsed,0u);
}

LUM_TEST(ClothingGhost, pickupWorldCollectsOnlyTheMissingItemFromOverlappingDrops) {
    GhostHuntFixture f; f.connect(); auto& client=f.fixture.bot;
    client.inventory().applyUpdate(3,kGhostTestJar,0);
    client.world().world().addDroppedItem({.uid=910,.itemId=kGhostTestGoggles,.count=1,.x=160,.y=160});
    client.world().world().addDroppedItem({.uid=911,.itemId=kGhostTestJar,.count=20,.x=160,.y=160});
    client.world().world().addDroppedItem({.uid=912,.itemId=kGhostTestGun,.count=1,.x=160,.y=160});
    bot::BotConfig::AutoGhostSettings settings; settings.pickupWorld=client.world().name();
    bot::AutoGhostTask task(settings); LUM_CHECK(task.start(client).isOk());
    LUM_CHECK(task.update(client,f.now)==bot::TaskState::Waiting);
    LUM_CHECK(client.ghostHuntSnapshot().phase==bot::GhostHuntPhase::Restocking);
    LUM_CHECK(task.update(client,f.now+1)==bot::TaskState::Waiting);
    LUM_CHECK_EQ(f.count(packetType::kItemActivateObjectRequest,911),size_t{1});
    LUM_CHECK_EQ(f.count(packetType::kItemActivateObjectRequest,910),size_t{0});
    LUM_CHECK_EQ(f.count(packetType::kItemActivateObjectRequest,912),size_t{0});
    GameUpdatePacket pickup; pickup.setPacketType(packetType::kItemChangeObject);
    pickup.setInnerNetId(4242); pickup.setValue(911); client.dispatchPacket(pickup);
    LUM_CHECK(client.inventory().has(kGhostTestJar));
    LUM_CHECK(task.update(client,f.now+1000)==bot::TaskState::Waiting);
    LUM_CHECK(client.ghostHuntSnapshot().phase==bot::GhostHuntPhase::Returning);
    task.update(client,f.now+1001); task.update(client,f.now+1002);
    LUM_CHECK(client.ghostHuntSnapshot().phase==bot::GhostHuntPhase::Searching);
    LUM_CHECK_EQ(f.count(packetType::kItemActivateObjectRequest,911),size_t{1});
    task.stop(client);
}

LUM_TEST(ClothingGhost, missingPickupSuppliesTimeOutAndCancellationStopsFurtherPickups) {
    GhostHuntFixture f; f.connect(); auto& client=f.fixture.bot;
    client.inventory().applyUpdate(3,kGhostTestJar,0);
    client.world().world().addDroppedItem({.uid=920,.itemId=kGhostTestGoggles,.count=1,.x=160,.y=160});
    bot::BotConfig::AutoGhostSettings settings; settings.pickupWorld=client.world().name();
    bot::AutoGhostTask task(settings); LUM_CHECK(task.start(client).isOk());
    task.update(client,f.now); task.update(client,f.now+1);
    LUM_CHECK_EQ(f.count(packetType::kItemActivateObjectRequest,920),size_t{0});
    LUM_CHECK(task.update(client,f.now+60001)==bot::TaskState::Failed);
    task.stop(client);
    client.world().world().addDroppedItem({.uid=921,.itemId=kGhostTestJar,.count=20,.x=160,.y=160});
    LUM_CHECK(task.update(client,f.now+60002)==bot::TaskState::Cancelled);
    LUM_CHECK_EQ(f.count(packetType::kItemActivateObjectRequest,921),size_t{0});
}

LUM_TEST(ClothingGhost, storageDepositsOnlyNewRewardsAndWaitsForTheInventoryConfirmation) {
    GhostHuntFixture f; f.connect(); auto& client=f.fixture.bot;
    client.inventory().applyUpdate(4,kGhostTestReward,5);
    bot::BotConfig::AutoGhostSettings settings; settings.targetCount=1; settings.storageWorld=client.world().name();
    bot::AutoGhostTask task(settings); f.beginPlacement(task);
    f.npc(8,game::npcType::kGhostJar,5,6,f.now+1); task.update(client,f.now+1);
    client.inventory().applyUpdate(4,kGhostTestReward,6);
    task.update(client,f.now+300);
    LUM_CHECK(client.ghostHuntSnapshot().phase==bot::GhostHuntPhase::Collecting);
    task.update(client,f.now+600);
    LUM_CHECK(client.ghostHuntSnapshot().phase==bot::GhostHuntPhase::Storing);
    LUM_CHECK_EQ(client.ghostHuntSnapshot().captured,1u);
    task.update(client,f.now+601);
    LUM_CHECK(std::ranges::any_of(f.texts,[](const auto& text){return text.find("action|drop")!=std::string::npos;}));
    const auto count=f.texts.size();
    task.update(client,f.now+1600);
    LUM_CHECK_EQ(f.texts.size(),count);
    LUM_CHECK(client.ghostHuntSnapshot().phase==bot::GhostHuntPhase::Storing);
    confirmInventoryDrop(client,kGhostTestReward);
    LUM_CHECK(std::ranges::any_of(f.texts,[](const auto& text) {
        return text.find("dialog_name|drop_item")!=std::string::npos && text.find("count|1")!=std::string::npos;
    }));
    client.inventory().applyUpdate(4,kGhostTestReward,5);
    LUM_CHECK(task.update(client,f.now+1900)==bot::TaskState::Completed);
    LUM_CHECK_EQ(client.inventory().countOf(kGhostTestReward),5u);
    LUM_CHECK_EQ(client.ghostHuntSnapshot().rewards,1u);
}

LUM_TEST(ClothingGhost, storageWithNoAcknowledgementNeverRepeatsTheDrop) {
    GhostHuntFixture f; f.connect(); auto& client=f.fixture.bot;
    bot::BotConfig::AutoGhostSettings settings; settings.targetCount=1; settings.storageWorld=client.world().name();
    bot::AutoGhostTask task(settings); f.beginPlacement(task);
    f.npc(8,game::npcType::kGhostJar,5,6,f.now+1); task.update(client,f.now+1);
    client.inventory().applyUpdate(4,kGhostTestReward,1);
    task.update(client,f.now+300); task.update(client,f.now+600); task.update(client,f.now+601);
    const auto count=f.texts.size();
    LUM_CHECK(task.update(client,f.now+11000)==bot::TaskState::Failed);
    LUM_CHECK_EQ(f.texts.size(),count);
    LUM_CHECK_EQ(client.inventory().countOf(kGhostTestReward),1u);
}

LUM_TEST(ClothingGhost, supplyWorldValidationAllowsAnOptionalDoorAndRejectsMalformedTargets) {
    bot::BotConfig::AutoGhostSettings settings;
    settings.pickupWorld="SUPPLY|Door42"; settings.storageWorld="STORAGE";
    LUM_CHECK(bot::AutoGhostTask::validate(settings).isOk());
    for(const std::string target:{"|DOOR","WORLD|","WORLD|A|B","WORLD\naction|x","BAD WORLD"}) {
        settings.pickupWorld=target;
        LUM_CHECK(!bot::AutoGhostTask::validate(settings).isOk());
    }
}

namespace {
void enterGhostFixtureWorld(GhostHuntFixture& f,const std::string& name) {
    WorldBuilder world; world.begin(name,24,24,24*24);
    for(int32_t y=0;y<24;++y) for(int32_t x=0;x<24;++x)
        WorldBuilder::tile(world.writer,(x==5 && y==7)?2:0,0,0,0);
    LUM_CHECK(f.fixture.bot.loadWorldData(world.finish()).isOk());
    f.fixture.bot.players().setLocalPlayer(4242);
    f.fixture.bot.players().add({.netId=4242,.userId=7,.name="Ghost fixture",.x=5,.y=5});
    f.fixture.bot.setState(bot::BotState::InWorld); f.wearAll();
}
}

LUM_TEST(ClothingGhost, pickupDoorIsJoinedOnceAndRestockingReturnsToTheOriginalHuntWorld) {
    GhostHuntFixture f; f.connect(); auto& client=f.fixture.bot;
    const auto hunt=client.world().name();
    client.inventory().applyUpdate(3,kGhostTestJar,0);
    bot::BotConfig::AutoGhostSettings settings; settings.pickupWorld="supply|Door42";
    bot::AutoGhostTask task(settings); LUM_CHECK(task.start(client).isOk());
    task.update(client,f.now); task.update(client,f.now+1);
    const auto joins=[&] {return std::ranges::count_if(f.texts,[](const auto& text){return text.find("SUPPLY|DOOR42")!=std::string::npos;});};
    LUM_CHECK_EQ(joins(),1);
    task.update(client,f.now+2); LUM_CHECK_EQ(joins(),1);
    enterGhostFixtureWorld(f,"SUPPLY");
    client.world().world().addDroppedItem({.uid=930,.itemId=kGhostTestJar,.count=30,.x=160,.y=160});
    task.update(client,f.now+3);
    LUM_CHECK_EQ(f.count(packetType::kItemActivateObjectRequest,930),size_t{1});
    LUM_CHECK_EQ(joins(),1);
    GameUpdatePacket pickup; pickup.setPacketType(packetType::kItemChangeObject);
    pickup.setInnerNetId(4242); pickup.setValue(930); client.dispatchPacket(pickup);
    task.update(client,f.now+1000);
    LUM_CHECK(client.ghostHuntSnapshot().phase==bot::GhostHuntPhase::Returning);
    client.pacer().reset(0); task.update(client,f.now+1001);
    LUM_CHECK(std::ranges::any_of(f.texts,[&](const auto& text){return text.find("name|"+hunt)!=std::string::npos;}));
    enterGhostFixtureWorld(f,hunt);
    task.update(client,f.now+1002); task.update(client,f.now+1003);
    LUM_CHECK(client.ghostHuntSnapshot().phase==bot::GhostHuntPhase::Searching);
    LUM_CHECK_EQ(client.inventory().countOf(kGhostTestJar),30u);
    LUM_CHECK_EQ(joins(),1);
    task.stop(client);
}

LUM_TEST(ClothingGhost, anUnexpectedSupplyDestinationFailsWithoutCollectingAnything) {
    GhostHuntFixture f; f.connect(); auto& client=f.fixture.bot;
    client.inventory().applyUpdate(3,kGhostTestJar,0);
    bot::BotConfig::AutoGhostSettings settings; settings.pickupWorld="SUPPLY";
    bot::AutoGhostTask task(settings); LUM_CHECK(task.start(client).isOk());
    task.update(client,f.now); task.update(client,f.now+1);
    enterGhostFixtureWorld(f,"WRONG");
    client.world().world().addDroppedItem({.uid=940,.itemId=kGhostTestJar,.count=30,.x=160,.y=160});
    LUM_CHECK(task.update(client,f.now+2)==bot::TaskState::Failed);
    LUM_CHECK_EQ(f.count(packetType::kItemActivateObjectRequest,940),size_t{0});
    task.stop(client);
}

LUM_TEST(ClothingGhost, independentHuntsKeepTheirTargetsShotsAndCancellationSeparate) {
    GhostHuntFixture first,second; first.connect(); second.connect();
    first.npc(7,game::npcType::kGhost,5,4,first.now);
    second.npc(9,game::npcType::kGhost,5,4,second.now);
    bot::AutoGhostTask a({}),b({});
    LUM_CHECK(a.start(first.fixture.bot).isOk()); LUM_CHECK(b.start(second.fixture.bot).isOk());
    a.update(first.fixture.bot,first.now); b.update(second.fixture.bot,second.now);
    LUM_CHECK_EQ(first.fixture.bot.ghostHuntSnapshot().target.value(),uint8_t{7});
    LUM_CHECK_EQ(second.fixture.bot.ghostHuntSnapshot().target.value(),uint8_t{9});
    const auto shots=first.fixture.bot.ghostHuntSnapshot().shots;
    a.stop(first.fixture.bot);
    LUM_CHECK(a.update(first.fixture.bot,first.now+250)==bot::TaskState::Cancelled);
    LUM_CHECK(b.update(second.fixture.bot,second.now+250)==bot::TaskState::Waiting);
    LUM_CHECK(second.fixture.bot.ghostHuntSnapshot().phase==bot::GhostHuntPhase::Placing);
    LUM_CHECK_EQ(first.fixture.bot.ghostHuntSnapshot().shots,shots);
    LUM_CHECK_EQ(first.count(packetType::kTileChangeRequest,kGhostTestJar),size_t{0});
    LUM_CHECK_EQ(second.count(packetType::kTileChangeRequest,kGhostTestJar),size_t{1});
    b.stop(second.fixture.bot);
}

LUM_TEST(ClothingGhost, aNetworkReceiptNewerThanTheFrameTimestampDoesNotDiscardTheGhost) {
    GhostHuntFixture f; f.connect(); auto& client=f.fixture.bot;
    const auto receipt=static_cast<uint64_t>(std::chrono::duration_cast<std::chrono::milliseconds>(
        std::chrono::steady_clock::now().time_since_epoch()).count());
    // The application took its frame timestamp before this NPC network receipt.
    const auto frame=receipt-1000;
    f.npc(7,game::npcType::kGhost,5,4,receipt);
    bot::AutoGhostTask task({}); LUM_CHECK(task.start(client).isOk());
    LUM_CHECK(task.update(client,frame)==bot::TaskState::Waiting);
    LUM_CHECK(client.ghostHuntSnapshot().phase==bot::GhostHuntPhase::Approaching);
    LUM_CHECK_EQ(client.ghostHuntSnapshot().target.value(),uint8_t{7});
    LUM_CHECK(client.ghostHuntSnapshot().shots>0);
    LUM_CHECK_EQ(f.count(packetType::kTileChangeRequest,kGhostTestJar),size_t{0});
    task.stop(client);
}
