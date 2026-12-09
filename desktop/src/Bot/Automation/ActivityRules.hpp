#pragma once

#include "Bot/Bot.hpp"
#include <optional>

namespace zephyr::bot::activity {
enum class Consciousness { Awake, ComingTo, Unconscious, NearComa };
struct SurgeryPatient {
    std::optional<double> temperature;
    std::optional<unsigned> incisions;
    std::optional<Consciousness> consciousness;
    std::string diagnosis;
    bool undiagnosed = false;
    bool heartStopped = false;
    bool pulseKnown = false, siteKnown = false;
    bool weakPulse = false, criticallyWeakPulse = false;
    bool bleeding = false, rapidBleeding = false;
    bool blind = false, impairedVision = false;
    bool dirty = false, feverRising = false;
    bool shattered = false, broken = false;
    bool loveStruck = false;
};
struct Choice {
    std::string button, reason;
    bool consumesTool = false;
};
struct CrimePatient {
    struct Fighter { std::string name, effects; int hp = 0, maxHp = 0; };
    Fighter player, villain;
};
std::optional<SurgeryPatient> surgeryPatient(const DialogRequest& dialog);
std::optional<CrimePatient> crimePatient(const DialogRequest& dialog);
Choice surgeryChoice(const DialogRequest& dialog, bool fixed);
Choice crimeChoice(const DialogRequest& dialog);
std::string normalized(std::string_view text);
std::optional<int> embeddedNumber(const DialogRequest& dialog, std::string_view key);
}
