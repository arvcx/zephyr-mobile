#pragma once

#include <array>
#include <cstdint>
#include <optional>
#include <string_view>

namespace zephyr::bot::surgery {

enum class Action : uint8_t { Sponge, Defibrillator, Transfusion, Splint, Stitches, Count };
enum class Visibility : uint8_t { Clear, Impaired, Obscured };
enum class Pulse : uint8_t { Strong, Steady, Weak, ExtremelyWeak, Stopped };
enum class Bleeding : uint8_t { None, Slight, Heavy };

struct State {
    std::optional<Visibility> visibility;
    std::optional<Pulse> pulse;
    std::optional<Bleeding> bleeding;
    std::optional<unsigned> incisions;
    std::optional<unsigned> brokenBones;
    std::optional<unsigned> shatteredBones;
    std::optional<bool> diagnosisFixed;
    std::array<bool, static_cast<size_t>(Action::Count)> available{};
    std::array<std::optional<unsigned>, static_cast<size_t>(Action::Count)> inventory{};
};

struct Config { unsigned minimumStock = 1; };
struct Decision {
    std::optional<Action> action;
    unsigned priority = 0;
    std::string_view reason;
    std::string_view preconditions;
    std::string_view expectedChange;
};

// A missing action is a pause, never permission to guess the next treatment.
[[nodiscard]] Decision evaluate(const State& state, const Config& config);

} // namespace zephyr::bot::surgery
