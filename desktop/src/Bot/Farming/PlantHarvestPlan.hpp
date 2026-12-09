#pragma once

#include <cstdint>
#include <string>
#include <vector>

namespace zephyr::bot {

struct PlantHarvestPlan {
    std::vector<std::string> farms;
    std::string storage;
    uint16_t seed = 0;
    bool splice = false;
    uint16_t spliceSeed = 0;
};

} // namespace zephyr::bot
