#include "Bot/Automation/SurgeryDecision.hpp"

#include <algorithm>

namespace zephyr::bot::surgery {
namespace {
Decision choose(const State& s, const Config& c, Action action, unsigned priority,
                std::string_view reason, std::string_view conditions, std::string_view change) {
    const auto i = static_cast<size_t>(action);
    if (!s.available[i]) return {std::nullopt, priority, "Required action is not available", conditions, change};
    if (!s.inventory[i]) return {std::nullopt, priority, "Required tool quantity is unknown", conditions, change};
    if (*s.inventory[i] < std::max(1u, c.minimumStock))
        return {std::nullopt, priority, "Required tool is below the minimum stock", conditions, change};
    return {action, priority, reason, conditions, change};
}
}

Decision evaluate(const State& s, const Config& c) {
    if (!s.visibility || !s.pulse)
        return {std::nullopt, 0, "Visibility or pulse is unknown", {}, {}};
    if (*s.visibility == Visibility::Obscured ||
        (*s.visibility == Visibility::Impaired && *s.pulse == Pulse::Stopped))
        return choose(s, c, Action::Sponge, 100, "Restore visibility", "Visibility obscured or heart stopped with impaired visibility", "Improve visibility");
    if (*s.pulse == Pulse::Stopped)
        return choose(s, c, Action::Defibrillator, 90, "Restart the stopped heart", "Heart stopped", "Restart heart");
    if (*s.pulse == Pulse::ExtremelyWeak)
        return choose(s, c, Action::Transfusion, 80, "Strengthen the dangerously weak pulse", "Extremely weak pulse", "Improve pulse");
    if (!s.diagnosisFixed || !s.brokenBones || !s.shatteredBones || !s.incisions || !s.bleeding)
        return {std::nullopt, 0, "Treatment progress is unknown", {}, {}};
    if (!*s.diagnosisFixed)
        return {std::nullopt, 0, "Diagnosis treatment is not supported by this engine yet", {}, {}};
    if (*s.shatteredBones)
        return {std::nullopt, 0, "Shattered bone treatment is not supported by this engine yet", {}, {}};
    if (*s.incisions || *s.bleeding != Bleeding::None)
        return choose(s, c, Action::Stitches, 50, "Close incisions and treat bleeding", "Diagnosis fixed; incision or bleeding present", "Reduce incisions or bleeding");
    if (*s.brokenBones)
        return choose(s, c, Action::Splint, 40, "Repair broken bones", "Diagnosis fixed; broken bone present", "Reduce broken bone count");
    return {std::nullopt, 0, "Await verified completion criteria", {}, {}};
}
} // namespace zephyr::bot::surgery
