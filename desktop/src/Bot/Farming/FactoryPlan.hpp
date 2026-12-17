#pragma once

#include <cstdint>
#include <string>

namespace zephyr::bot {

struct FactoryPlan {
    std::string world;
    std::string storage;
    uint16_t seed = 0;
    int32_t left = 0;
    int32_t right = 0;
    int32_t floorY = 1;
    int32_t breakX = 0;
    int32_t breakY = 0;
    int32_t grinderX = 0;
    int32_t grinderY = 0;
    int32_t dropX = 0;
    int32_t dropY = 0;
    uint32_t threshold = 180;
};

} // namespace zephyr::bot
