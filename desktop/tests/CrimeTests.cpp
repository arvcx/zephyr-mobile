#include "Game/Items/CrimeCombat.hpp"
#include "Game/Items/ItemDatabase.hpp"
#include "TestHarness.hpp"
#include <algorithm>
#include <cstdio>

using namespace zephyr::game::crime;
namespace {
Battle scenario(CardId p,CardId v){
    auto b=battle(villains()[0],20);
    b.player.deck={p,CardId::Heat,CardId::Shards,CardId::Strength,CardId::Fist};
    for(int i=1;i<5;++i)if(b.player.deck[i]==p)b.player.deck[i]=CardId::Regeneration;
    b.villain.deck={v,CardId::Heat,CardId::Shards,CardId::Strength,CardId::Fist};
    b.villain.hp=b.villain.maxHp=20;return b;
}
}
LUM_TEST(Crime, elementalCycleCancelsTheLosingAttack){
    for(auto pair:{std::pair{CardId::Shards,CardId::Heat},std::pair{CardId::Heat,CardId::Strength},
                   std::pair{CardId::Strength,CardId::Fist},std::pair{CardId::Fist,CardId::Shards}}){
        auto b=scenario(pair.first,pair.second);LUM_CHECK(play(b,0,0));
        LUM_CHECK_EQ(b.player.hp,20);LUM_CHECK_EQ(b.villain.hp,19);
    }
    auto b=scenario(CardId::Heat,CardId::Fist);LUM_CHECK(play(b,0,0));
    LUM_CHECK_EQ(b.player.hp,19);LUM_CHECK_EQ(b.villain.hp,19);
}
LUM_TEST(Crime, cooldownIsOneFullSkippedTurnAndPulseSkipsTwo){
    auto b=scenario(CardId::Pulse,CardId::Heat);LUM_CHECK(play(b,0,0));
    auto choices=legal(b.player);LUM_CHECK(std::find(choices.begin(),choices.end(),0)==choices.end());
    LUM_CHECK(play(b,2,1));choices=legal(b.player);LUM_CHECK(std::find(choices.begin(),choices.end(),0)==choices.end());
    LUM_CHECK(play(b,1,2));choices=legal(b.player);LUM_CHECK(std::find(choices.begin(),choices.end(),0)!=choices.end());
}
LUM_TEST(Crime, reflectionAndConditionalDamage){
    auto b=scenario(CardId::Mirror,CardId::DeathRay);LUM_CHECK(play(b,0,0));
    LUM_CHECK_EQ(b.player.hp,20);LUM_CHECK_EQ(b.villain.hp,16);
    b=scenario(CardId::Crush,CardId::Fist);LUM_CHECK(play(b,0,0));LUM_CHECK_EQ(b.villain.hp,17);
    b=scenario(CardId::Crush,CardId::Shards);LUM_CHECK(play(b,0,0));LUM_CHECK_EQ(b.villain.hp,20);
}
LUM_TEST(Crime, healingAndExpiration){
    auto b=scenario(CardId::Regeneration,CardId::Barrier);b.player.hp=10;
    LUM_CHECK(play(b,0,0));LUM_CHECK_EQ(b.player.hp,11);LUM_CHECK_EQ(b.player.regeneration,1);
    LUM_CHECK(play(b,2,2));LUM_CHECK_EQ(b.player.hp,11);LUM_CHECK_EQ(b.player.regeneration,0);
    b=scenario(CardId::Overheat,CardId::Heat);LUM_CHECK(play(b,0,0));LUM_CHECK_EQ(b.player.overheat,1);
    LUM_CHECK(play(b,1,2));LUM_CHECK_EQ(b.player.overheat,0);LUM_CHECK_EQ(b.villain.hp,18);
}
LUM_TEST(Crime, liquifyReplacesThePreviousDisabledSlot){
    auto b=scenario(CardId::Liquify,CardId::Fist);LUM_CHECK(play(b,0,0));LUM_CHECK_EQ(b.villain.melted,0);
    LUM_CHECK(play(b,1,1));LUM_CHECK(play(b,0,4));LUM_CHECK_EQ(b.villain.melted,4);
}
LUM_TEST(Crime, frozenAndTapedHandsCanForceAPass){
    auto b=scenario(CardId::Frost,CardId::Strength);LUM_CHECK(play(b,0,0));
    for(int i:legal(b.villain))LUM_CHECK(i<0||card(b.villain.deck[i]).element==Element::Fire);
    b.player.frozen=1;b.player.taped=2;b.player.tapedElement=Element::Fire;
    LUM_CHECK_EQ(legal(b.player).front(),-1);
}
LUM_TEST(Crime, allCardsHaveExecutableEffectsOrArePassive){
    LUM_CHECK_EQ(cards().size(),34u);
    for(const auto& c:cards()){
        auto b=scenario(c.id,CardId::Fist);
        if(c.passive()){auto options=legal(b.player);LUM_CHECK(std::find(options.begin(),options.end(),0)==options.end());}
        else {LUM_CHECK(play(b,0,0));LUM_CHECK(valid(b));LUM_CHECK_EQ(b.turn,1);}
    }
}
LUM_TEST(Crime, starAndHarvestArePassiveAndEquipmentDoesNotStack){
    auto b=scenario(CardId::DeathRay,CardId::Fist);b.player.deck[4]=CardId::Harvest;b.villain.deck[4]=CardId::Star;
    b.player.hp=10;LUM_CHECK(play(b,0,0));LUM_CHECK_EQ(b.player.hp,9);
    const std::vector<std::string> names={"Macho Mustache","Prickly Pet","Avocado Advocate","Petals of Purity","Royal Petals of Purity","Battle Boots","Super-Dragon Mask"};
    const auto e=equipment(names);b=battle(villains()[0],8,e);LUM_CHECK_EQ(b.player.hp,10);LUM_CHECK_EQ(b.villain.hp,6);
    LUM_CHECK(e.redraw&&e.extraXp);
}
LUM_TEST(Crime, presetsAreCompleteAndDuplicatesAreRetained){
    LUM_CHECK_EQ(villains().size(),19u);
    for(const auto& v:villains()){
        LUM_CHECK(v.hp>0);LUM_CHECK(!std::string(v.conditions).empty());
        LUM_CHECK_EQ(battle(v,8).result,v.randomDeck?Result::Invalid:Result::Running);
        for(auto id:v.recommended)LUM_CHECK(static_cast<unsigned>(id)<cards().size());
    }
    LUM_CHECK_EQ(villains()[4].deck[0],villains()[4].deck[1]);
    LUM_CHECK_EQ(villains()[6].deck[3],villains()[6].deck[4]);
}
LUM_TEST(Crime, invalidActionsAreAtomicAndHiddenChoicesAreIgnored){
    auto b=scenario(CardId::Heat,CardId::Fist);const auto before=b;
    LUM_CHECK(!play(b,9,0));LUM_CHECK_EQ(b.turn,before.turn);LUM_CHECK(b.random==before.random);
    LUM_CHECK_EQ(choose(b,Strategy::Optimal,0),choose(b,Strategy::Optimal,4));
    b.player.deck[0]=CardId::Count;LUM_CHECK(!valid(b));LUM_CHECK(!play(b,0,0));
    LUM_CHECK_EQ(battle(villains()[0],0).result,Result::Invalid);
}
LUM_TEST(Crime, simulationsAreReproducibleAndPrintMeasuredBenchmarks){
    const auto a=simulate(0,8,{},42,10),b=simulate(0,8,{},42,10);
    LUM_CHECK(a.error.empty());LUM_CHECK(b.error.empty());
    for(int i=0;i<3;++i){const auto& x=a.strategies[i];const auto& y=b.strategies[i];
        LUM_CHECK_EQ(x.wins,y.wins);LUM_CHECK_EQ(x.turns,y.turns);
        LUM_CHECK_EQ(x.battles,10);LUM_CHECK(x.worstTurns<=128);
        std::printf("Crime benchmark Firebug strategy=%d seed=42 n=10 wins=%d losses=%d draws=%d avg=%.2f worst=%d ms=%.3f\n",i,x.wins,x.losses,x.draws,x.turns/10.0,x.worstTurns,x.milliseconds);
    }
}
LUM_TEST(Crime, everyVillainRunsWithKnownOrObservedDeck){
    for(size_t i=0;i<villains().size();++i){
        const auto observed=villains()[i].randomDeck?std::optional<Deck>(villains()[0].deck):std::nullopt;
        const auto s=simulate(i,8,{},72,1,observed);LUM_CHECK(s.error.empty());
        for(const auto& mode:s.strategies)LUM_CHECK_EQ(mode.battles,1);
    }
    LUM_CHECK(!simulate(8,8,{},1,1).error.empty());
}
LUM_TEST(Crime, shieldsRevivalWarningsAndAlienEggHaveObservableEffects){
    auto b=scenario(CardId::Barrier,CardId::Strength);LUM_CHECK(play(b,0,0));LUM_CHECK_EQ(b.player.hp,20);
    b=scenario(CardId::EggShield,CardId::Strength);LUM_CHECK(play(b,0,0));LUM_CHECK_EQ(b.player.hp,20);
    b=scenario(CardId::Heat,CardId::Fist);b.player.hp=1;b.player.revive=2;
    LUM_CHECK(play(b,0,0));LUM_CHECK_EQ(b.player.hp,1);LUM_CHECK_EQ(b.player.revive,0);
    b=scenario(CardId::Ban,CardId::Strength);b.villain.warnings=2;
    LUM_CHECK(play(b,0,0));LUM_CHECK_EQ(b.result,Result::Victory);
    b=scenario(CardId::Heat,CardId::Fist);b.player.alien=3;b.player.alienElements=1;
    LUM_CHECK(play(b,0,0));LUM_CHECK_EQ(b.player.hp,14);LUM_CHECK_EQ(b.player.alien,0);
}
LUM_TEST(Crime, cosmicProbabilitiesAreSeededAndNeverPlayable){
    int nebulaActivations=0,cometActivations=0,lunarActivations=0;
    for(uint32_t seed=0;seed<200;++seed){
        auto b=scenario(CardId::Strength,CardId::Heat);b.player.deck[4]=CardId::Nebula;b.random.seed(seed);
        LUM_CHECK(play(b,0,0));nebulaActivations+=b.villain.hp<20;
        b=scenario(CardId::Heat,CardId::Strength);b.player.deck[4]=CardId::Comet;b.random.seed(seed);
        LUM_CHECK(play(b,0,0));cometActivations+=b.villain.hp==18;
        b=scenario(CardId::Heat,CardId::Fist);b.player.hp=5;b.player.deck[4]=CardId::Lunar;b.random.seed(seed);
        LUM_CHECK(play(b,0,0));lunarActivations+=b.player.hp==5;
    }
    for(int count:{nebulaActivations,cometActivations,lunarActivations})LUM_CHECK(count>0&&count<200);
}
