// Included by GameTests.cpp after its shared temporary-tree fixtures.
#include "Core/ClientIdentityUpdater.hpp"
#include "Core/Encoding.hpp"
#include "Game/Net/ClientIdentityProfile.hpp"
#include "Protocol/Crypto.hpp"
#include <condition_variable>
#include <mutex>
#include <stdexcept>

namespace {
struct ClientProfileTestKeys {
    std::string privateKey, publicKey;
    static const ClientProfileTestKeys& instance() {
        static const ClientProfileTestKeys keys=[] {
            const auto pair=crypto::generateRsaKeyPair(2048);
            LUM_CHECK(pair.hasValue());
            return ClientProfileTestKeys{pair.value().first,pair.value().second};
        }();
        return keys;
    }
    std::string envelope(std::string_view payload) const {
        const auto signature=crypto::signRsaSha256(payload,privateKey);
        LUM_CHECK(signature.hasValue());
        core::JsonValue result=core::JsonValue::object();
        result.set("payload",core::base64Encode(payload));
        result.set("signature",core::base64Encode(signature.value()));
        return result.dump();
    }
};

struct ClientProfileIdentityGuard {
    game::GrowtopiaConstants saved=game::growtopiaConstants();
    ClientProfileIdentityGuard() {
        game::GrowtopiaConstants baseline;
        baseline.protocol=baseline.redirectProtocol=228;
        baseline.gameVersion="5.62";
        baseline.compatibilityRevision=0;
        baseline.greetingFields={{"adc","1"}};
        game::setGrowtopiaConstants(std::move(baseline));
    }
    ~ClientProfileIdentityGuard() { game::setGrowtopiaConstants(std::move(saved)); }
};

core::JsonValue updaterReleaseFixture(uint64_t revision=100,uint32_t protocol=229,
                                      std::string version="5.63",int schema=1) {
    core::JsonValue fields=core::JsonValue::object();
    fields.set("adc","1");
    // This extra is synthetic schema evidence, never an invented production field.
    fields.set("verified_test_flag","fixture-only");
    core::JsonValue profile=core::JsonValue::object();
    profile.set("schema",schema); profile.set("revision",revision);
    profile.set("protocol",protocol); profile.set("redirect_protocol",protocol);
    profile.set("game_version",version); profile.set("greeting_fields",std::move(fields));
    core::JsonValue release=core::JsonValue::object();
    release.set("version",version); release.set("client_identity",std::move(profile));
    return release;
}

void checkUpdaterIdentity(uint64_t revision=100,uint32_t protocol=229,std::string_view version="5.63") {
    const auto active=game::growtopiaConstants();
    LUM_CHECK_EQ(active.compatibilityRevision,revision);
    LUM_CHECK_EQ(active.protocol,protocol); LUM_CHECK_EQ(active.redirectProtocol,protocol);
    LUM_CHECK_EQ(active.gameVersion,std::string(version));
}
}

LUM_TEST(ClientIdentityUpdater, verifiedFutureProfilePersistsAndRestoresWithoutFetching) {
    ClientProfileIdentityGuard identity;
    TempTree tree("identity-updater-persist");
    const auto path=(tree.path/"config.json").string();
    const auto& keys=ClientProfileTestKeys::instance();
    const auto envelope=keys.envelope(updaterReleaseFixture().dump());
    core::Config config;
    unsigned calls=0;
    core::ClientIdentityUpdater updater(config,path,"https://fixture.invalid/client-profile",
        [&]()->core::Result<std::string>{++calls;return envelope;},keys.publicKey);
    LUM_CHECK(updater.refresh().isOk());
    checkUpdaterIdentity();
    LUM_CHECK_EQ(config.getString("client.profile_cache"),envelope);
    LUM_CHECK(std::filesystem::is_regular_file(path));
    LUM_CHECK(updater.refresh().isOk()); LUM_CHECK_EQ(calls,1u);
    const auto active=game::growtopiaConstants();
    const auto greeting=bot::BotConnection::buildLoginGreeting(std::to_string(active.protocol),
        "fixture-token","0,1,1",active.gameVersion,"0",false,active.greetingFields);
    LUM_CHECK(greeting.find("protocol|229\n")!=std::string::npos);
    LUM_CHECK(greeting.find("adc|1\n")!=std::string::npos);
    LUM_CHECK(greeting.find("verified_test_flag|fixture-only\n")!=std::string::npos);

    game::setGrowtopiaConstants(game::GrowtopiaConstants{});
    core::Config restartedConfig; LUM_CHECK(restartedConfig.load(path).isOk());
    unsigned restartedFetches=0;
    core::ClientIdentityUpdater restarted(restartedConfig,path,"https://fixture.invalid/client-profile",
        [&]()->core::Result<std::string>{++restartedFetches;return Error(ErrorCode::SOCKET_CLOSED,"offline fixture");},keys.publicKey);
    LUM_CHECK(restarted.restore().isOk()); checkUpdaterIdentity();
    LUM_CHECK_EQ(restartedFetches,0u);
}

LUM_TEST(ClientIdentityUpdater, unsignedTamperedMalformedAndRollbackProfilesPreserveTheLastIdentity) {
    ClientProfileIdentityGuard identity;
    TempTree tree("identity-updater-refusals"); const auto path=(tree.path/"config.json").string();
    const auto& keys=ClientProfileTestKeys::instance();
    const auto good=keys.envelope(updaterReleaseFixture().dump());
    core::Config config;
    core::ClientIdentityUpdater accepted(config,path,"fixture",[&]()->core::Result<std::string>{return good;},keys.publicKey);
    LUM_CHECK(accepted.refresh().isOk()); checkUpdaterIdentity();
    const auto original=game::growtopiaConstants().greetingFields;

    auto tampered=core::JsonValue::parse(good); LUM_CHECK(tampered.hasValue());
    tampered.value().set("payload",core::base64Encode(updaterReleaseFixture(101,230,"5.64").dump()));
    auto mismatched=updaterReleaseFixture(101); mismatched.set("version","5.64");
    core::JsonValue missing=core::JsonValue::object(); missing.set("version","5.63");
    const std::vector<std::string> refused={
        updaterReleaseFixture().dump(),
        tampered.value().dump(),
        keys.envelope(updaterReleaseFixture(101,229,"5.63",2).dump()),
        keys.envelope(updaterReleaseFixture(99).dump()),
        keys.envelope(updaterReleaseFixture(101,228,"5.62").dump()),
        keys.envelope(mismatched.dump()),
        keys.envelope(missing.dump()),
        std::string(64*1024+1,'x')
    };
    for(const auto& body:refused) {
        core::ClientIdentityUpdater updater(config,path,"fixture",[&]()->core::Result<std::string>{return body;},keys.publicKey);
        LUM_CHECK(!updater.refresh(true).isOk());
        checkUpdaterIdentity();
        LUM_CHECK(game::growtopiaConstants().greetingFields==original);
        LUM_CHECK_EQ(config.getString("client.profile_cache"),good);
    }
}

LUM_TEST(ClientIdentityUpdater, offlineRefreshKeepsTheVerifiedCacheAndBrieflyCachesItsFailure) {
    ClientProfileIdentityGuard identity;
    TempTree tree("identity-updater-offline"); const auto path=(tree.path/"config.json").string();
    const auto& keys=ClientProfileTestKeys::instance();
    const auto good=keys.envelope(updaterReleaseFixture().dump());
    core::Config config; config.setString("client.profile_cache",good);
    unsigned calls=0;
    core::ClientIdentityUpdater updater(config,path,"fixture",[&]()->core::Result<std::string>{
        ++calls; return Error(ErrorCode::SOCKET_TIMEOUT,"offline fixture");
    },keys.publicKey);
    LUM_CHECK(updater.restore().isOk()); checkUpdaterIdentity();
    LUM_CHECK(!updater.refresh().isOk()); LUM_CHECK_EQ(calls,1u);
    LUM_CHECK(!updater.refresh().isOk()); LUM_CHECK_EQ(calls,1u);
    LUM_CHECK_EQ(config.getString("client.profile_cache"),good); checkUpdaterIdentity();
}

LUM_TEST(ClientIdentityUpdater, disabledUpdatesNeverFetchOrRestoreEvenASignedCache) {
    ClientProfileIdentityGuard identity;
    TempTree tree("identity-updater-disabled");
    const auto& keys=ClientProfileTestKeys::instance();
    core::Config config;
    config.setString("client.profile_cache",keys.envelope(updaterReleaseFixture().dump()));
    config.setBool("client.auto_update",false);
    unsigned calls=0;
    core::ClientIdentityUpdater updater(config,(tree.path/"config.json").string(),"fixture",
        [&]()->core::Result<std::string>{++calls;return std::string("unused");},keys.publicKey);
    LUM_CHECK(updater.restore().isOk()); LUM_CHECK(updater.refresh().isOk()); LUM_CHECK(updater.refresh(true).isOk());
    LUM_CHECK_EQ(calls,0u); checkUpdaterIdentity(0,228,"5.62");
    LUM_CHECK(!std::filesystem::exists(tree.path/"config.json"));
}

LUM_TEST(ClientIdentityUpdater, concurrentForcedRefreshesShareTheCompletedProbe) {
    ClientProfileIdentityGuard identity;
    TempTree tree("identity-updater-forced"); const auto& keys=ClientProfileTestKeys::instance();
    const auto body=keys.envelope(updaterReleaseFixture().dump());
    core::Config config;
    std::mutex mutex; std::condition_variable gate;
    bool entered=false,released=false; unsigned calling=0;
    std::atomic<unsigned> probes{0},successes{0};
    core::ClientIdentityUpdater updater(config,(tree.path/"config.json").string(),"fixture",
        [&]()->core::Result<std::string>{
            ++probes;
            std::unique_lock lock(mutex); entered=true; gate.notify_all();
            gate.wait(lock,[&]{return released;}); return body;
        },keys.publicKey);
    std::vector<std::jthread> workers;
    workers.emplace_back([&]{if(updater.refresh(true).isOk()) ++successes;});
    {std::unique_lock lock(mutex); gate.wait(lock,[&]{return entered;});}
    for(unsigned i=0;i<7;++i) workers.emplace_back([&]{
        {std::lock_guard lock(mutex); ++calling;} gate.notify_all();
        if(updater.refresh(true).isOk()) ++successes;
    });
    {std::unique_lock lock(mutex); gate.wait(lock,[&]{return calling==7;});}
    // Keep the network callback blocked while each signalled caller enters refresh.
    std::this_thread::sleep_for(std::chrono::milliseconds(50));
    {std::lock_guard lock(mutex); released=true;} gate.notify_all();
    for(auto& worker:workers) worker.join();
    LUM_CHECK_EQ(successes.load(),8u); LUM_CHECK_EQ(probes.load(),1u); checkUpdaterIdentity();
    LUM_CHECK(updater.refresh(true).isOk()); LUM_CHECK_EQ(probes.load(),1u);
}

LUM_TEST(ClientIdentityUpdater, throwingFetchReleasesWaitersAndAllowsAForcedRecovery) {
    ClientProfileIdentityGuard identity;
    TempTree tree("identity-updater-exception"); const auto& keys=ClientProfileTestKeys::instance();
    const auto body=keys.envelope(updaterReleaseFixture().dump());
    core::Config config; std::atomic<unsigned> probes{0},failures{0};
    core::ClientIdentityUpdater updater(config,(tree.path/"config.json").string(),"fixture",
        [&]()->core::Result<std::string>{
            if(++probes==1) {std::this_thread::sleep_for(std::chrono::milliseconds(50)); throw std::runtime_error("fixture fetch failure");}
            return body;
        },keys.publicKey);
    std::vector<std::jthread> workers;
    for(unsigned i=0;i<8;++i) workers.emplace_back([&]{if(!updater.refresh().isOk()) ++failures;});
    for(auto& worker:workers) worker.join();
    LUM_CHECK_EQ(failures.load(),8u); LUM_CHECK_EQ(probes.load(),1u);
    checkUpdaterIdentity(0,228,"5.62");
    LUM_CHECK(updater.refresh(true).isOk()); LUM_CHECK_EQ(probes.load(),2u); checkUpdaterIdentity();
}

LUM_TEST(ClientIdentityUpdater, reentrantConfigurationCallbackCannotDeadlockTheRefresh) {
    ClientProfileIdentityGuard identity;
    TempTree tree("identity-updater-listener"); const auto& keys=ClientProfileTestKeys::instance();
    const auto body=keys.envelope(updaterReleaseFixture().dump());
    core::Config config; core::ClientIdentityUpdater* active=nullptr;
    core::Status recursive; unsigned callbacks=0;
    config.setListener([&](std::string_view key,const core::JsonValue&) {
        if(key=="client.profile_cache") {++callbacks; recursive=active->refresh(true);}
    });
    core::ClientIdentityUpdater updater(config,(tree.path/"config.json").string(),"fixture",
        [&]()->core::Result<std::string>{return body;},keys.publicKey);
    active=&updater;
    LUM_CHECK(updater.refresh().isOk()); LUM_CHECK_EQ(callbacks,1u);
    LUM_CHECK(!recursive.isOk()); LUM_CHECK(recursive.error().code()==ErrorCode::UPDATE_CHECK_IN_PROGRESS);
    checkUpdaterIdentity();
}
