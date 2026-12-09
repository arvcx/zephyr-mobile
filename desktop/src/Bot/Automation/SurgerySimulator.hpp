#pragma once

#include "Bot/Automation/SurgeryDecision.hpp"

namespace zephyr::bot::surgery {

// Synthetic post-treatment scenario; transitions are not captured game data.
class Simulator {
public:
    enum class Status { Idle, Running, Paused, Completed, Stopped };
    void start();
    void pause();
    void resume();
    void stop();
    void step();
    [[nodiscard]] const State& state() const { return state_; }
    [[nodiscard]] Status status() const { return status_; }
    [[nodiscard]] unsigned turns() const { return turns_; }
    [[nodiscard]] Decision decision() const { return evaluate(state_, {}); }
private:
    State state_;
    Status status_ = Status::Idle;
    unsigned turns_ = 0;
};
}
