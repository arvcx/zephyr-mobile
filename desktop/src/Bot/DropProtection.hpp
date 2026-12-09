#pragma once
#include <chrono>
#include <map>
#include <mutex>
#include <set>
#include <span>
#include <string>
#include <unordered_map>
#include <vector>
#include "Game/World/World.hpp"

namespace zephyr::bot {
// Correlates a confirmed local drop request with the resulting object UID.
// The wire's spawn packet has no verified dropper id; exact ownership remains
// ambiguous when another player drops the same count at the same spot/time.
class DropProtection {
public:
    uint64_t expect(std::string world,uint16_t item,int32_t x,int32_t y,
                    std::span<const game::DroppedItem> before,uint32_t count=0);
    bool contains(const std::string& world,const game::DroppedItem& drop);
    void forget(const std::string& world,uint32_t uid);
    void cancel(uint64_t token);
private:
    struct Expected {
        uint64_t token;
        std::string world;
        uint16_t item;
        int32_t x,y;
        uint32_t count;
        std::chrono::steady_clock::time_point expires;
        std::unordered_map<uint32_t,uint8_t> before;
    };
    std::mutex mutex_;
    uint64_t sequence_=0;
    std::vector<Expected> expected_;
    std::set<std::pair<std::string,uint32_t>> protected_;
};
}
