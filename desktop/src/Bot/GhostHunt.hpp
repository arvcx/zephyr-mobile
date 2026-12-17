#pragma once

#include <cstdint>
#include <optional>
#include <string>

namespace zephyr::bot {
enum class GhostHuntPhase { Idle, Preparing, Searching, Approaching, Placing, Arming, Capturing, Collecting, Completed, Failed, Stopped, Restocking, Storing, Returning };

struct GhostHuntSnapshot {
    GhostHuntPhase phase = GhostHuntPhase::Idle;
    std::string detail;
    std::optional<uint8_t> target;
    int32_t jarX = -1, jarY = -1;
    uint32_t captured = 0, jarsUsed = 0, missed = 0, shots = 0, rewards = 0;
};
const char* toString(GhostHuntPhase phase) noexcept;
}
