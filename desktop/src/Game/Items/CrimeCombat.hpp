#pragma once

#include <array>
#include <cstdint>
#include <optional>
#include <random>
#include <span>
#include <string>
#include <string_view>
#include <vector>

namespace zephyr::game { class ItemDatabase; }
namespace zephyr::game::crime {
enum class Element { Fire, Ice, Muscle, Lightning, Cosmic };
enum class CardId {
    Heat, Incinerate, Flame, Liquify, Overheat, Shards, Frost, Barrier, Puddle, Mirror,
    Strength, Speed, Enrage, Crush, Regeneration, Fist, Storm, Charge, Pulse, Revive,
    Virus, DeathRay, Tape, Ban, Alien, Lucky, EggShield, Backbreaker, Spear,
    Star, Comet, Lunar, Harvest, Nebula, Count
};
enum class Strategy { Preset, Adaptive, Optimal };
enum class Result { Running, Victory, Defeat, Draw, TurnLimit, Invalid };
using Deck = std::array<CardId, 5>;
struct Card {
    CardId id;
    const char* name;
    Element element;
    int damage = 0;
    int healing = 0;
    int cooldown = 1;
    const char* effect = "";
    bool passive() const { return element == Element::Cosmic; }
};
struct Villain {
    const char* name;
    const char* category;
    int hp;
    Deck deck;
    Deck recommended;
    const char* conditions;
    bool randomDeck = false;
    Strategy strategy = Strategy::Preset;
    const char* verification = "Community wiki; not server verified";
};
std::span<const Card> cards();
std::span<const Villain> villains();
const Card& card(CardId id);
std::optional<uint16_t> itemId(CardId id, const ItemDatabase& items);
bool counters(Element a, Element b);
struct Equipment {
    bool health = false;
    bool strength = false;
    bool redraw = false;
    bool extraXp = false;
};
Equipment equipment(std::span<const std::string> wornNames);
struct Fighter {
    int hp = 8;
    int maxHp = 8;
    Deck deck{};
    std::array<int, 5> cooldown{};
    int melted = -1;
    int frozen = 0;
    int taped = 0;
    Element tapedElement = Element::Cosmic;
    int overheat = 0;
    bool charged = false;
    bool enraged = false;
    bool barrier = false;
    int flame = 0;
    int puddle = 0;
    int storm = 0;
    int regeneration = 0;
    int revive = 0;
    int zombies = 0;
    int warnings = 0;
    int alien = 0;
    unsigned alienElements = 0;
    int eggShield = 0;
    int exhausted = 0;
    int reveal = 0;
};
struct Turn {
    int playerSlot = -1;
    int villainSlot = -1;
    int playerHp = 0;
    int villainHp = 0;
};
struct Battle {
    Fighter player;
    Fighter villain;
    int turn = 0;
    Result result = Result::Running;
    std::array<Turn, 128> history{};
    std::mt19937 random{1};
};
// Base player HP is an explicit scenario input, never inferred from bot level.
Battle battle(const Villain& villain, int playerHp, Equipment bonuses = {}, uint32_t seed = 1);
std::vector<int> legal(const Fighter& fighter);
bool valid(const Battle& state);
bool play(Battle& state, int playerSlot, int villainSlot);
// A revealed choice is accepted only while Super Speed's reveal is active.
int choose(const Battle& state, Strategy mode, std::optional<int> revealed = std::nullopt,
           int nodeBudget = 1024);
struct Stats {
    int battles = 0;
    int wins = 0;
    int losses = 0;
    int draws = 0;
    int turns = 0;
    int worstTurns = 0;
    double milliseconds = 0;
};
struct Simulation {
    std::array<Stats, 3> strategies{};
    Battle last;
    std::string error;
};
Simulation simulate(size_t villain, int playerHp, Equipment bonuses, uint32_t seed, int runs,
                    std::optional<Deck> observedDeck = std::nullopt);
const char* resultName(Result result);
std::string effects(const Fighter& fighter);
} // namespace zephyr::game::crime
