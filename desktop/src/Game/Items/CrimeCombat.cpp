#include "Game/Items/CrimeCombat.hpp"
#include "Game/Items/ItemDatabase.hpp"

#include <algorithm>
#include <chrono>
#include <cmath>
#include <limits>
#include <stdexcept>

namespace zephyr::game::crime {
namespace {
using C = CardId;
using E = Element;
// ReleaseXollvm decodes string literals at runtime.
const std::array<Card, 34> catalogue{{
    {C::Heat,"Heat Vision",E::Fire,1},
    {C::Incinerate,"Incinerate",E::Fire,1,0,1,"2 damage against Muscle"},
    {C::Flame,"Flame On!",E::Fire,0,1,1,"Retaliate for 1 on hits for next 3 turns"},
    {C::Liquify,"Liquify",E::Fire,1,0,1,"Disable opposing played card; replace previous melt"},
    {C::Overheat,"Overheat",E::Fire,0,0,1,"Next turn Fire +1 damage and immune to Ice counter"},
    {C::Shards,"Ice Shards",E::Ice,1},
    {C::Frost,"Frost Breath",E::Ice,0,0,1,"Only Fire may be played next turn"},
    {C::Barrier,"Ice Barrier",E::Ice,0,0,1,"Absorb next hit; Lightning bypasses"},
    {C::Puddle,"Puddle",E::Ice,0,0,1,"Punish Lightning for 1 for next 3 turns"},
    {C::Mirror,"Frozen Mirror",E::Ice,1,0,1,"Reflect Fire card effects"},
    {C::Strength,"Super Strength",E::Muscle,1},
    {C::Speed,"Super Speed",E::Muscle,1,0,2,"Reveal opponent choice on next turn"},
    {C::Enrage,"Enrage",E::Muscle,0,0,1,"Block 1 this turn; next hit +1"},
    {C::Crush,"Crush",E::Muscle,0,0,1,"3 damage only against Lightning"},
    {C::Regeneration,"Regeneration",E::Muscle,0,1,1,"Heal 1 now and next turn"},
    {C::Fist,"Shocking Fist",E::Lightning,1},
    {C::Storm,"Thunderstorm",E::Lightning,0,0,1,"1 damage on next 2 turns; Muscle hit ends storm"},
    {C::Charge,"Overcharge",E::Lightning,0,0,1,"Lightning +1 until hit by Muscle"},
    {C::Pulse,"Megawatt Pulse",E::Lightning,2,0,2},
    {C::Revive,"Resuscitate",E::Lightning,0,0,1,"Recover to 1 HP from lethal attack in next 3 turns"},
    {C::Virus,"g-Virus",E::Muscle,0,0,1,"Zombie attacks each turn and absorbs 1 incoming damage"},
    {C::DeathRay,"Death Ray",E::Fire,3},
    {C::Tape,"Duct Tape",E::Lightning,0,0,1,"Disable opponent's played element for next 3 turns"},
    {C::Ban,"Ban Hammer",E::Ice,0,0,1,"Third warning defeats opponent"},
    {C::Alien,"Alien Egg",E::Ice,0,0,1,"Repeated element in next 4 turns causes 5 damage"},
    {C::Lucky,"Lucky Shot",E::Muscle,0,0,1,"Random element and 0..4 damage"},
    {C::EggShield,"Egg Shield",E::Ice,0,0,1,"Block 1-damage attacks for 4 turns; larger hit shatters"},
    {C::Backbreaker,"Atomic Backbreaker",E::Fire,1,0,1,"Follow with random card from hand"},
    {C::Spear,"Pineapple Spear",E::Lightning,3,0,1,"Exhaust next turn except Lightning; 1 damage even if countered"},
    {C::Star,"Star Burst",E::Cosmic,0,0,0,"Retaliate for 1 when hit for more than 1"},
    {C::Comet,"Comet Strike",E::Cosmic,0,0,0,"25% chance +1 damage when countering"},
    {C::Lunar,"Lunar Barrier",E::Cosmic,0,0,0,"At <=25% HP, 25% chance to deflect damage"},
    {C::Harvest,"Life Harvest",E::Cosmic,0,0,0,"Heal 1 when dealing more than 1 damage"},
    {C::Nebula,"Nebula Gas",E::Cosmic,0,0,0,"25% chance a countered card still works"}
}};
constexpr Deck ice{C::Mirror,C::Shards,C::Regeneration,C::Fist,C::Heat};
constexpr Deck lightning{C::Storm,C::Fist,C::Charge,C::Heat,C::Regeneration};
constexpr Deck fire{C::Overheat,C::Incinerate,C::Regeneration,C::Shards,C::Fist};
constexpr Deck muscle{C::Enrage,C::Crush,C::Regeneration,C::Shards,C::Heat};
const std::array<Villain,19> presets{{
    {"The Firebug","Normal",8,{C::Heat,C::Incinerate,C::Flame,C::Liquify,C::Overheat},ice,"Alternate Frozen Mirror and Ice Shards"},
    {"Jimmy Snow","Normal",8,{C::Shards,C::Frost,C::Barrier,C::Puddle,C::Mirror},lightning,"Alternate Thunderstorm and Shocking Fist"},
    {"Big Bertha","Normal",8,{C::Strength,C::Speed,C::Enrage,C::Crush,C::Regeneration},fire,"Alternate Overheat and Incinerate"},
    {"Shockinator","Normal",8,{C::Fist,C::Storm,C::Charge,C::Pulse,C::Revive},muscle,"Alternate Enrage and Crush"},
    {"Generic Thug #17","Mastermind",10,{C::Strength,C::Strength,C::Enrage,C::Puddle,C::Mirror},{C::Incinerate,C::Flame,C::Fist,C::Storm,C::Pulse},"Duplicate Super Strength; Fire pair with 3 Lightning"},
    {"Professor Pummel","Mastermind",10,{C::Incinerate,C::Liquify,C::Speed,C::Enrage,C::Regeneration},{C::Incinerate,C::Flame,C::Fist,C::Shards,C::Heat},"Alternate Incinerate and Flame On!"},
    {"Dragon Hand","Mastermind",10,{C::Incinerate,C::Incinerate,C::Charge,C::Pulse,C::Pulse},{C::Crush,C::Regeneration,C::Shards,C::Mirror,C::Frost},"Duplicate Incinerate and Megawatt Pulse"},
    {"Kat 5","Mastermind",10,{C::Shards,C::Frost,C::Barrier,C::Storm,C::Pulse},{C::Charge,C::Fist,C::Storm,C::Heat,C::Regeneration},"Open Overcharge; alternate Lightning attacks"},
    {"Ms. Terry","Supervillain",14,{}, {C::Incinerate,C::Pulse,C::Mirror,C::Regeneration,C::Speed},"Random hand: simulation requires an observed deck",true},
    {"Z. Everett Koop","Supervillain",12,{C::Shards,C::Barrier,C::Virus,C::Virus,C::Fist},{C::Incinerate,C::Flame,C::Fist,C::Storm,C::Pulse},"Duplicate g-Virus"},
    {"Dr. Destructo","Supervillain",16,{C::Overheat,C::DeathRay,C::Mirror,C::Enrage,C::Pulse},{C::Frost,C::Mirror,C::Strength,C::Regeneration,C::Enrage},"Freeze and reflect; Overheat bypasses Ice counters"},
    {"Almighty Seth","Supervillain",18,{C::Incinerate,C::Flame,C::Frost,C::Storm,C::Tape},{C::Crush,C::Regeneration,C::Shards,C::Frost,C::Mirror},"Duct Tape disables one element"},
    {"Devil Ham","Supervillain",18,{C::Incinerate,C::Mirror,C::Ban,C::Crush,C::Revive},{C::Frost,C::Mirror,C::Fist,C::Storm,C::Pulse},"Three Ban Hammer warnings end battle"},
    {"H.R. Geiger","Supervillain",15,{C::Liquify,C::Alien,C::Regeneration,C::Storm,C::Star},{C::Flame,C::Regeneration,C::Storm,C::Charge,C::Pulse},"Alien Egg punishes repeated elements; Star Burst passive"},
    {"Paddy O'Malice","Event",15,{C::Liquify,C::Frost,C::Enrage,C::Lucky,C::Storm},{C::Heat,C::Incinerate,C::Regeneration,C::Fist,C::Pulse},"Lucky Shot has random element and damage"},
    {"Bunny Barko","Event",15,{C::Frost,C::Mirror,C::EggShield,C::Crush,C::Speed},{C::Overheat,C::Incinerate,C::Fist,C::Storm,C::Pulse},"Egg Shield blocks single-point attacks"},
    {"El Peligro","Event",15,{C::Backbreaker,C::Mirror,C::Strength,C::Speed,C::Fist},{C::Liquify,C::Strength,C::Regeneration,C::Enrage,C::Speed},"Atomic Backbreaker follows with another card"},
    {"Pine-Fresh","Event",15,{C::Flame,C::Frost,C::Speed,C::Charge,C::Spear},{C::Crush,C::Regeneration,C::Shards,C::Frost,C::Mirror},"Pineapple Spear retains 1 damage when countered"},
    {"The Harvester","Event",20,{C::Incinerate,C::Mirror,C::Crush,C::Pulse,C::Harvest},{C::Frost,C::Mirror,C::Regeneration,C::Fist,C::Heat},"Life Harvest heals after attacks above 1 damage"}
}};
bool has(const Fighter& f, C id) { return std::find(f.deck.begin(),f.deck.end(),id)!=f.deck.end(); }
bool good(C id) { return static_cast<unsigned>(id)<catalogue.size(); }
bool chance(std::mt19937& rng) { return rng()%4==0; }
int randomIndex(std::mt19937& rng, int size) { return static_cast<int>(rng()%static_cast<unsigned>(size)); }
void tick(Fighter& f) {
    for (int& cd:f.cooldown) cd=std::max(0,cd-1);
    for (int* t:{&f.frozen,&f.taped,&f.overheat,&f.flame,&f.puddle,&f.storm,
                 &f.regeneration,&f.revive,&f.alien,&f.eggShield,&f.exhausted,&f.reveal}) *t=std::max(0,*t-1);
    if (!f.alien) f.alienElements=0;
}
struct Action { C id; E element; int damage; int slot; bool active=true; };
Action action(const Fighter& f,int slot,std::mt19937& rng) {
    if (slot<0) return {C::Heat,E::Cosmic,0,-1,false};
    const auto& c=card(f.deck[slot]);
    if(c.id==C::Lucky) return {c.id,static_cast<E>(rng()%4),randomIndex(rng,5),slot};
    return {c.id,c.element,c.damage,slot};
}
void prepare(Fighter& self,Fighter& other,const Action& a,const Action& b,int& block) {
    if (!a.active) return;
    switch(a.id) {
    case C::Flame:self.flame=3;break;
    case C::Liquify:other.melted=b.slot;break;
    case C::Overheat:self.overheat=1;break;
    case C::Frost:other.frozen=1;break;
    case C::Barrier:self.barrier=true;break;
    case C::Puddle:other.puddle=3;break;
    case C::Speed:self.reveal=1;break;
    case C::Enrage:self.enraged=true;block=1;break;
    case C::Regeneration:self.regeneration=1;break;
    case C::Storm:self.storm=2;break;
    case C::Charge:self.charged=true;break;
    case C::Revive:self.revive=3;break;
    case C::Virus:++self.zombies;break;
    case C::Tape:other.taped=3;other.tapedElement=b.element;break;
    case C::Ban:++other.warnings;break;
    case C::Alien:other.alien=4;other.alienElements=0;break;
    case C::EggShield:self.eggShield=4;break;
    case C::Spear:self.exhausted=1;break;
    default:break;
    }
}
int hit(Fighter& receiver,int amount,E element,int block,std::mt19937& rng) {
    amount=std::max(0,amount-block);
    if(!amount)return 0;
    if(receiver.barrier && element!=E::Lightning){receiver.barrier=false;return 0;}
    if(receiver.eggShield){if(amount==1)return 0;receiver.eggShield=0;}
    if(has(receiver,C::Lunar)&&receiver.hp*4<=receiver.maxHp&&chance(rng))return 0;
    const int absorbed=std::min(amount,receiver.zombies);
    receiver.zombies-=absorbed;amount-=absorbed;
    if(amount>0&&element==E::Muscle){receiver.charged=false;receiver.storm=0;}
    return amount;
}
float utility(const Battle& b) {
    if(b.result==Result::Victory)return 10000.0f-static_cast<float>(b.turn);
    if(b.result==Result::Defeat)return -10000.0f;
    return static_cast<float>(b.player.hp*12-b.villain.hp*10+b.player.zombies*8-b.villain.zombies*8+
        (b.player.charged?4:0)-(b.villain.charged?4:0));
}
float search(const Battle& b,int depth,int& budget) {
    if(depth==0||budget<=0||b.result!=Result::Running)return utility(b);
    const auto choices=legal(b.player),foes=legal(b.villain);
    float best=-std::numeric_limits<float>::infinity();
    for(int p:choices){float total=0;int n=0;
        for(int v:foes){if(budget<=0)break;--budget;auto next=b;play(next,p,v);total+=search(next,depth-1,budget);++n;}
        if(n)best=std::max(best,total/static_cast<float>(n));
    }
    return std::isfinite(best)?best:utility(b);
}
} // namespace
std::span<const Card> cards(){return catalogue;}
std::span<const Villain> villains(){return presets;}
const Card& card(C id){if(!good(id))throw std::invalid_argument("Unknown crime card");return catalogue[static_cast<size_t>(id)];}
std::optional<uint16_t> itemId(C id,const ItemDatabase& items){
    const auto& c=card(id);
    const std::string name=std::string(c.passive()?"Cosmic Power - ":"Superpower - ")+c.name;
    const auto* item=items.find(name);
    if(!item||item->id>65535)return std::nullopt;
    return static_cast<uint16_t>(item->id);
}
bool counters(E a,E b){return (a==E::Ice&&b==E::Fire)||(a==E::Fire&&b==E::Muscle)||
    (a==E::Muscle&&b==E::Lightning)||(a==E::Lightning&&b==E::Ice);}
Equipment equipment(std::span<const std::string> names){
    Equipment e;
    for(const auto& n:names){
        e.health|=n=="Super Logo - Crown"||n=="Avocado Advocate"||n=="Healing Antennae"||
            n=="Petals of Purity"||n=="Royal Petals of Purity";
        e.strength|=n=="Macho Mustache"||n=="Prickly Pet";
        e.redraw|=n=="Battle Boots";e.extraXp|=n=="Super-Dragon Mask";
    }
    return e;
}
Battle battle(const Villain& v,int hp,Equipment e,uint32_t seed){
    Battle b;b.random.seed(seed);b.player.deck=v.recommended;b.villain.deck=v.deck;
    if(v.randomDeck||hp<1||hp>1000||v.hp<1){b.result=Result::Invalid;return b;}
    b.player.hp=b.player.maxHp=hp+(e.health?2:0);
    b.villain.hp=b.villain.maxHp=std::max(1,v.hp-(e.strength?2:0));
    if(!valid(b))b.result=Result::Invalid;
    return b;
}
std::vector<int> legal(const Fighter& f){
    std::vector<int> out;out.reserve(5);
    for(int i=0;i<5;++i){if(!good(f.deck[i]))continue;const auto& c=card(f.deck[i]);
        if(c.passive()||f.cooldown[i]>0||i==f.melted)continue;
        if((f.frozen&&c.element!=E::Fire)||(f.exhausted&&c.element!=E::Lightning)||
           (f.taped&&c.element==f.tapedElement))continue;
        out.push_back(i);
    }
    if(out.empty())out.push_back(-1); // Forced pass, never an arbitrary illegal card.
    return out;
}
bool valid(const Battle& b){
    if(b.turn<0||b.turn>128)return false;
    if(b.result==Result::Running&&(!b.player.hp||!b.villain.hp))return false;
    for(size_t i=0;i<b.player.deck.size();++i)
        for(size_t j=i+1;j<b.player.deck.size();++j)
            if(b.player.deck[i]==b.player.deck[j])return false;
    for(const Fighter* f:{&b.player,&b.villain}){
        if(f->maxHp<1||f->maxHp>1002||f->hp>f->maxHp||f->hp<0||f->melted < -1||f->melted>4)return false;
        for(auto id:f->deck)if(!good(id))return false;
        for(int cd:f->cooldown)if(cd<0||cd>128)return false;
        for(int t:{f->frozen,f->taped,f->overheat,f->flame,f->puddle,f->storm,
                   f->regeneration,f->revive,f->zombies,f->warnings,f->alien,
                   f->eggShield,f->exhausted,f->reveal})if(t<0||t>128)return false;
    }
    return true;
}
bool play(Battle& b,int p,int v){
    if(b.result!=Result::Running||!valid(b)||b.turn>=128)return false;
    const auto lp=legal(b.player),lv=legal(b.villain);
    if(std::find(lp.begin(),lp.end(),p)==lp.end()||std::find(lv.begin(),lv.end(),v)==lv.end())return false;
    auto a=action(b.player,p,b.random),c=action(b.villain,v,b.random);
    const auto oldP=b.player,oldV=b.villain;
    const bool pc=a.active&&c.active&&counters(a.element,c.element)&&!(c.element==E::Fire&&oldV.overheat);
    const bool vc=a.active&&c.active&&counters(c.element,a.element)&&!(a.element==E::Fire&&oldP.overheat);
    const bool reflectP=pc&&a.id==C::Mirror,reflectV=vc&&c.id==C::Mirror;
    a.active&=!vc;c.active&=!pc;
    if(vc&&!reflectV&&has(oldP,C::Nebula)&&chance(b.random))a.active=true;
    if(pc&&!reflectP&&has(oldV,C::Nebula)&&chance(b.random))c.active=true;
    tick(b.player);tick(b.villain);
    int blockP=0,blockV=0;
    prepare(b.player,b.villain,a,c,blockP);prepare(b.villain,b.player,c,a,blockV);
    const auto damage=[](const Action& x,const Action& y,const Fighter& f){
        if(!x.active)return x.id==C::Spear&&x.slot>=0?1:0;
        int d=x.damage;
        if(x.id==C::Incinerate&&y.element==E::Muscle)d=2;
        if(x.id==C::Crush)d=y.element==E::Lightning?3:0;
        if(d>0){if(f.enraged)++d;if(x.element==E::Lightning&&f.charged)++d;
            if(x.element==E::Fire&&f.overheat)++d;}
        return d;
    };
    int rawP=damage(a,c,oldP),rawV=damage(c,a,oldV);
    if(pc&&has(oldP,C::Comet)&&chance(b.random))++rawP;
    if(vc&&has(oldV,C::Comet)&&chance(b.random))++rawV;
    int dp=hit(b.villain,rawP,a.element,blockV,b.random);
    int dv=hit(b.player,rawV,c.element,blockP,b.random);
    if(reflectP){auto reflected=c;reflected.active=true;dp+=hit(b.villain,damage(reflected,a,oldV),c.element,0,b.random);
        prepare(b.villain,b.villain,reflected,reflected,blockV);}
    if(reflectV){auto reflected=a;reflected.active=true;dv+=hit(b.player,damage(reflected,c,oldP),a.element,0,b.random);
        prepare(b.player,b.player,reflected,reflected,blockP);}
    // The follow-up is another active card, excluding this Backbreaker itself.
    const auto follow=[&](const Fighter& f,const Action& x,const Action& y){
        if(!x.active||x.id!=C::Backbreaker)return Action{C::Heat,E::Cosmic,0,-1,false};
        std::array<int,5> candidates{};int count=0;
        for(int i=0;i<5;++i)if(f.deck[i]!=C::Backbreaker&&!card(f.deck[i]).passive())candidates[count++]=i;
        if(!count)return Action{C::Heat,E::Cosmic,0,-1,false};
        auto followup=action(f,candidates[randomIndex(b.random,count)],b.random);
        followup.active=!(y.active&&counters(y.element,followup.element));
        return followup;
    };
    const auto followP=follow(oldP,a,c),followV=follow(oldV,c,a);
    prepare(b.player,b.villain,followP,c,blockP);
    prepare(b.villain,b.player,followV,a,blockV);
    dp+=hit(b.villain,damage(followP,c,oldP),followP.element,0,b.random);
    dv+=hit(b.player,damage(followV,a,oldV),followV.element,0,b.random);
    if(dp>0&&oldP.enraged)b.player.enraged=false;
    if(dv>0&&oldV.enraged)b.villain.enraged=false;
    int extraP=(oldP.storm?1:0)+oldP.zombies,extraV=(oldV.storm?1:0)+oldV.zombies;
    if(dp>0&&oldV.flame)++extraV;
    if(dv>0&&oldP.flame)++extraP;
    if(dp>1&&has(oldV,C::Star))++extraV;
    if(dv>1&&has(oldP,C::Star))++extraP;
    if(a.slot>=0&&oldP.puddle&&a.element==E::Lightning)++extraV;
    if(c.slot>=0&&oldV.puddle&&c.element==E::Lightning)++extraP;
    const auto egg=[&](Fighter& f,const Fighter& old,const Action& x){
        if(!old.alien||x.slot<0||x.element==E::Cosmic)return 0;
        const unsigned bit=1u<<static_cast<unsigned>(x.element);
        if(old.alienElements&bit){f.alien=0;f.alienElements=0;return 5;}
        f.alienElements|=bit;return 0;
    };
    extraV+=egg(b.player,oldP,a);extraP+=egg(b.villain,oldV,c);
    extraP=hit(b.villain,extraP,E::Cosmic,0,b.random);
    extraV=hit(b.player,extraV,E::Cosmic,0,b.random);
    int healP=(a.active?card(a.id).healing:0)+(oldP.regeneration?1:0)+(dp>1&&has(oldP,C::Harvest)?1:0)+
        (followP.active?card(followP.id).healing:0);
    int healV=(c.active?card(c.id).healing:0)+(oldV.regeneration?1:0)+(dv>1&&has(oldV,C::Harvest)?1:0)+
        (followV.active?card(followV.id).healing:0);
    b.player.hp=std::clamp(b.player.hp+healP-dv-extraV,0,b.player.maxHp);
    b.villain.hp=std::clamp(b.villain.hp+healV-dp-extraP,0,b.villain.maxHp);
    if(!b.player.hp&&oldP.revive){b.player.hp=1;b.player.revive=0;}
    if(!b.villain.hp&&oldV.revive){b.villain.hp=1;b.villain.revive=0;}
    if(b.player.warnings>=3)b.player.hp=0;
    if(b.villain.warnings>=3)b.villain.hp=0;
    if(p>=0)b.player.cooldown[p]=card(oldP.deck[p]).cooldown;
    if(v>=0)b.villain.cooldown[v]=card(oldV.deck[v]).cooldown;
    b.history[b.turn++]={p,v,b.player.hp,b.villain.hp};
    if(!b.player.hp||!b.villain.hp)b.result=b.player.hp?Result::Victory:b.villain.hp?Result::Defeat:Result::Draw;
    else if(b.turn==128)b.result=Result::TurnLimit;
    return true;
}
int choose(const Battle& b,Strategy mode,std::optional<int> revealed,int nodeBudget){
    if(b.result!=Result::Running||!valid(b))return -1;
    auto ours=legal(b.player),foes=legal(b.villain);
    if(revealed&&b.player.reveal&&std::find(foes.begin(),foes.end(),*revealed)!=foes.end())foes={*revealed};
    if(mode==Strategy::Preset){
        // First two recommended cards are the documented rotation; heal when needed.
        if(b.player.hp*2<b.player.maxHp)for(int i:ours)if(i>=0&&b.player.deck[i]==C::Regeneration)return i;
        for(int i:ours)if(i>=0&&i<2)return i;
    }
    const int budget=std::clamp(nodeBudget,25,4096);
    const int perCandidate=std::max(1,budget/static_cast<int>(ours.size()));
    float best=-std::numeric_limits<float>::infinity();int choice=ours.front();
    for(int p:ours){float total=0;int remaining=perCandidate;
        for(int v:foes){auto next=b;
            // Decision evaluation uses common deterministic samples, never the live RNG state.
            next.random.seed(static_cast<uint32_t>(b.turn*31+v+2));
            play(next,p,v);total+=search(next,mode==Strategy::Optimal?1:0,remaining);
        }
        const float score=total/static_cast<float>(foes.size());
        if(score>best){best=score;choice=p;}
    }
    return choice;
}
Simulation simulate(size_t index,int hp,Equipment e,uint32_t seed,int runs,std::optional<Deck> observedDeck){
    Simulation out;
    if(index>=presets.size()||runs<1||runs>1000){out.error="Choose a villain and 1..1000 battles";return out;}
    auto preset=presets[index];
    if(preset.randomDeck){
        if(!observedDeck){out.error="Ms. Terry requires an observed five-card deck";return out;}
        preset.deck=*observedDeck;preset.randomDeck=false;
    }
    for(int mode=0;mode<3;++mode){
        auto& stats=out.strategies[mode];const auto start=std::chrono::steady_clock::now();
        for(int i=0;i<runs;++i){auto b=battle(preset,hp,e,seed+static_cast<uint32_t>(i));
            if(b.result==Result::Invalid){out.error="Invalid combat scenario";return out;}
            while(b.result==Result::Running){const auto options=legal(b.villain);
                const int v=options[randomIndex(b.random,static_cast<int>(options.size()))];
                const auto revealed=b.player.reveal?std::optional<int>(v):std::nullopt;
                const int p=choose(b,static_cast<Strategy>(mode),revealed);
                if(!play(b,p,v)){out.error="Illegal simulator transition";return out;}
            }
            ++stats.battles;stats.wins+=b.result==Result::Victory;stats.losses+=b.result==Result::Defeat;
            stats.draws+=b.result!=Result::Victory&&b.result!=Result::Defeat;
            stats.turns+=b.turn;stats.worstTurns=std::max(stats.worstTurns,b.turn);out.last=std::move(b);
        }
        stats.milliseconds=std::chrono::duration<double,std::milli>(std::chrono::steady_clock::now()-start).count();
    }
    return out;
}
const char* resultName(Result r){switch(r){case Result::Running:return "Running";case Result::Victory:return "Victory";
    case Result::Defeat:return "Defeat";case Result::Draw:return "Draw";case Result::TurnLimit:return "Turn limit";default:return "Invalid";}}
std::string effects(const Fighter& f){
    std::string out;const auto add=[&](const char* label,int duration){if(duration){if(!out.empty())out+=" | ";out+=label;out+=" "+std::to_string(duration);}};
    add("Frozen",f.frozen);add("Taped",f.taped);add("Flame",f.flame);add("Storm",f.storm);add("Puddle",f.puddle);
    add("Revive",f.revive);add("Egg",f.alien);add("Zombies",f.zombies);add("Warnings",f.warnings);
    add("Overheat",f.overheat);add("Charge",f.charged);add("Enrage",f.enraged);add("Barrier",f.barrier);
    add("Regeneration",f.regeneration);add("Egg Shield",f.eggShield);add("Exhausted",f.exhausted);add("Reveal",f.reveal);
    return out.empty()?"None":out;
}
} // namespace zephyr::game::crime
