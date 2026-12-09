#include "Bot/Automation/SurgerySimulator.hpp"

namespace zephyr::bot::surgery {
void Simulator::start() {
    state_ = {};
    state_.visibility = Visibility::Clear;
    state_.pulse = Pulse::Strong;
    state_.bleeding = Bleeding::Slight;
    state_.incisions = 1;
    state_.brokenBones = 1;
    state_.shatteredBones = 0;
    state_.diagnosisFixed = true;
    for (auto action : {Action::Stitches, Action::Splint}) {
        const auto i = static_cast<size_t>(action);
        state_.available[i] = true;
        state_.inventory[i] = 1;
    }
    turns_ = 0;
    status_ = Status::Running;
}
void Simulator::pause() { if (status_ == Status::Running) status_ = Status::Paused; }
void Simulator::resume() { if (status_ == Status::Paused) status_ = Status::Running; }
void Simulator::stop() { if (status_ == Status::Running || status_ == Status::Paused) status_ = Status::Stopped; }
void Simulator::step() {
    if (status_ != Status::Running) return;
    const auto next = decision();
    if (!next.action) { status_ = Status::Paused; return; }
    const auto index = static_cast<size_t>(*next.action);
    if (*next.action == Action::Stitches) {
        state_.incisions = 0;
        state_.bleeding = Bleeding::None;
    } else if (*next.action == Action::Splint) {
        state_.brokenBones = 0;
    } else {
        status_ = Status::Paused;
        return;
    }
    --*state_.inventory[index];
    ++turns_;
    if (*state_.incisions == 0 && *state_.brokenBones == 0 && *state_.bleeding == Bleeding::None)
        status_ = Status::Completed;
}
}
