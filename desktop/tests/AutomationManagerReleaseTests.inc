#include <stdexcept>

namespace {
struct ReleaseLifecycleTask final : bot::AutomationTask {
    std::string label="release-fixture";
    unsigned starts=0,updates=0,stops=0;
    bool throwStart=false,throwStop=false;
    bot::TaskState result=bot::TaskState::Waiting;
    std::function<void(bot::Bot&)> startCallback;
    const char* name()const override{return label.c_str();}
    core::Status start(bot::Bot& owner)override {
        ++starts;
        if(startCallback) startCallback(owner);
        if(throwStart) throw std::runtime_error("fixture startup failure");
        return core::Status::ok();
    }
    bot::TaskState update(bot::Bot&,uint64_t)override{++updates;return result;}
    void stop(bot::Bot&)override{++stops;if(throwStop)throw std::runtime_error("fixture cleanup failure");}
};
}

LUM_TEST(AutomationRelease, unverifiedActivitiesAreRefusedBeforeStartupAndSendNoPackets) {
    GhostHuntFixture f; f.connect(); auto& client=f.fixture.bot;
    std::vector<bot::TaskPtr> activities{
        std::make_shared<bot::AutoGhostTask>(bot::BotConfig::AutoGhostSettings{}),
        std::make_shared<bot::LiveDialogTask>(bot::LiveDialogTask::Kind::Crime),
        std::make_shared<bot::LiveDialogTask>(bot::LiveDialogTask::Kind::Surgery)};
    for(const auto& task:activities) {
        const auto status=client.automation()->enqueue(task);
        LUM_CHECK(!status.isOk());
        LUM_CHECK(status.error().toString().find("temporarily disabled")!=std::string::npos);
    }
    client.automation()->tick(f.now);
    LUM_CHECK(client.automation()->idle());
    LUM_CHECK(f.actions.empty());LUM_CHECK(f.texts.empty());
    for(const std::string_view name:{"auto-farm","auto-geiger","factory","farm rotation","auto-cook"})
        LUM_CHECK(bot::AutomationManager::disabledReason(name).empty());
}

LUM_TEST(AutomationRelease, aQueuedOrRunningActivityCannotBypassTheDisabledPolicy) {
    CollectingBot f;auto& manager=*f.bot.automation();
    auto pending=std::make_shared<ReleaseLifecycleTask>();
    LUM_CHECK(manager.enqueue(pending).isOk());pending->label="auto-crime";
    manager.tick(1000);LUM_CHECK(manager.idle());LUM_CHECK_EQ(pending->starts,0u);
    auto running=std::make_shared<ReleaseLifecycleTask>();
    LUM_CHECK(manager.enqueue(running).isOk());manager.tick(2000);
    LUM_CHECK_EQ(running->updates,1u);running->label="auto-ghost";
    manager.tick(3000);LUM_CHECK(manager.idle());
    LUM_CHECK_EQ(running->updates,1u);LUM_CHECK_EQ(running->stops,1u);
}

LUM_TEST(AutomationRelease, aThrowingStartupIsCleanedUpWithoutUpdatingOrCrashing) {
    CollectingBot f;auto task=std::make_shared<ReleaseLifecycleTask>();task->throwStart=true;
    auto& manager=*f.bot.automation();LUM_CHECK(manager.enqueue(task).isOk());
    manager.tick(1000);LUM_CHECK(manager.idle());
    LUM_CHECK_EQ(task->starts,1u);LUM_CHECK_EQ(task->updates,0u);LUM_CHECK_EQ(task->stops,1u);
    LUM_CHECK_EQ(manager.stats().failed,uint64_t{1});
}

LUM_TEST(AutomationRelease, startupCanCancelItsOwnQueueWithoutDeadlockingOrRunningAfterCancellation) {
    CollectingBot f;auto task=std::make_shared<ReleaseLifecycleTask>();
    task->startCallback=[](bot::Bot& owner){owner.automation()->cancelAll();};
    auto& manager=*f.bot.automation();LUM_CHECK(manager.enqueue(task).isOk());
    manager.tick(1000);LUM_CHECK(manager.idle());
    LUM_CHECK_EQ(task->starts,1u);LUM_CHECK_EQ(task->updates,0u);LUM_CHECK(task->stops>=1);
}

LUM_TEST(AutomationRelease, terminalObserversCanQueueMoreWorkAfterCleanupWithoutDeadlocking) {
    core::EventBus bus;ItemDatabase items;
    bot::Bot client(88,bot::BotConfig{},&bus,&items);
    auto& manager=*client.automation();
    auto first=std::make_shared<ReleaseLifecycleTask>();first->result=bot::TaskState::Completed;
    auto next=std::make_shared<ReleaseLifecycleTask>();next->label="followup-fixture";
    bool observed=false;
    const auto subscription=bus.subscribe(core::EventType::TaskStateChanged,[&](const auto&) {
        LUM_CHECK_EQ(first->stops,1u);
        LUM_CHECK(manager.idle());
        LUM_CHECK(manager.enqueue(next).isOk());observed=true;
    });
    LUM_CHECK(manager.enqueue(first).isOk());manager.tick(1000);
    LUM_CHECK(observed);LUM_CHECK(manager.hasTask(next));
    manager.tick(2000);LUM_CHECK_EQ(next->starts,1u);LUM_CHECK_EQ(next->updates,1u);
    bus.unsubscribe(subscription.id);manager.cancelAll();
}

LUM_TEST(AutomationRelease, cleanupExceptionsDoNotEscapeOrLeaveTheTaskQueued) {
    CollectingBot f;auto task=std::make_shared<ReleaseLifecycleTask>();task->throwStop=true;
    task->result=bot::TaskState::Completed;
    auto& manager=*f.bot.automation();LUM_CHECK(manager.enqueue(task).isOk());
    manager.tick(1000);LUM_CHECK(manager.idle());LUM_CHECK_EQ(task->stops,1u);
}

LUM_TEST(AutomationRelease, playerSnapshotsOwnTheirStringsAndStateAcrossWorldClear) {
    game::PlayerManager players;
    players.setLocalPlayer(7);
    players.add({.netId=7,.userId=42,.name="Snapshot owner",.country="id",.x=5,.y=6});
    const auto byId=players.playerSnapshot(7);
    const auto byName=players.playerSnapshot(std::string_view("Snapshot owner"));
    const auto all=players.playerSnapshots();
    LUM_CHECK(byId && byName); LUM_CHECK_EQ(all.size(),size_t{1});
    LUM_CHECK(players.updatePosition(7,8,9,1,0,game::PlayerState::Walking));
    players.clear();
    LUM_CHECK(!players.playerSnapshot(7));
    LUM_CHECK_EQ(byId->name,std::string("Snapshot owner"));
    LUM_CHECK_EQ(byName->country,std::string("id"));
    LUM_CHECK_EQ(byId->x,5);LUM_CHECK_EQ(all.front().y,6);
}
