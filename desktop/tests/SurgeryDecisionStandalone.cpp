#include "Bot/Automation/SurgeryDecision.hpp"
#include "Bot/Automation/SurgerySimulator.hpp"
#include <cassert>

using namespace zephyr::bot::surgery;

int main() {
    State s;
    Config c;
    assert(!evaluate(s, c).action);
    s.visibility = Visibility::Impaired;
    s.pulse = Pulse::Stopped;
    auto sponge = static_cast<size_t>(Action::Sponge);
    s.available[sponge] = true;
    s.inventory[sponge] = 1;
    assert(evaluate(s, c).action == Action::Sponge);
    s.inventory[sponge] = 0;
    assert(!evaluate(s, c).action);
    s.visibility = Visibility::Clear;
    auto defib = static_cast<size_t>(Action::Defibrillator);
    s.available[defib] = true;
    s.inventory[defib] = 1;
    assert(evaluate(s, c).action == Action::Defibrillator);
    s.pulse = Pulse::Strong;
    s.diagnosisFixed = true;
    s.incisions = 0;
    s.brokenBones = 1;
    s.shatteredBones = 0;
    s.bleeding = Bleeding::None;
    auto splint = static_cast<size_t>(Action::Splint);
    s.available[splint] = true;
    s.inventory[splint] = 2;
    assert(evaluate(s, c).action == Action::Splint);
    c.minimumStock = 3;
    assert(!evaluate(s, c).action);
    s.diagnosisFixed = false;
    assert(!evaluate(s, c).action);

    // Synthetic case: only the post-diagnosis subset is modeled here.
    // This does not establish the game's actual transition behavior.
    s.diagnosisFixed = true;
    s.incisions = 1;
    s.brokenBones = 1;
    s.bleeding = Bleeding::Slight;
    auto stitches = static_cast<size_t>(Action::Stitches);
    s.available[stitches] = true;
    s.inventory[stitches] = 1;
    c.minimumStock = 1;
    unsigned turns = 0;
    while (turns < 3) {
        auto decision = evaluate(s, c);
        if (!decision.action) break;
        if (*decision.action == Action::Stitches) {
            s.incisions = 0;
            s.bleeding = Bleeding::None;
            --*s.inventory[stitches];
        } else if (*decision.action == Action::Splint) {
            --*s.brokenBones;
            --*s.inventory[splint];
        } else {
            assert(false);
        }
        ++turns;
    }
    assert(turns == 2);
    assert(*s.incisions == 0 && *s.brokenBones == 0);
    assert(!evaluate(s, c).action);

    Simulator first, second;
    first.start();
    second.start();
    first.pause();
    first.step();
    assert(first.turns() == 0);
    first.resume();
    first.step();
    assert(first.turns() == 1 && second.turns() == 0);
    first.step();
    assert(first.status() == Simulator::Status::Completed);
    second.stop();
    second.step();
    assert(second.status() == Simulator::Status::Stopped && second.turns() == 0);
}
