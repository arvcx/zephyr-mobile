#include "Bot/DropProtection.hpp"
#include <algorithm>
#include <cmath>

namespace zephyr::bot {
uint64_t DropProtection::expect(std::string world,uint16_t item,int32_t x,int32_t y,
                              std::span<const game::DroppedItem> before,uint32_t count) {
    const auto now=std::chrono::steady_clock::now();
    Expected expected{0,std::move(world),item,x,y,count,now+std::chrono::seconds(15),{}};
    for(const auto& drop:before) if(drop.itemId==item) expected.before.emplace(drop.uid,drop.count);
    const std::lock_guard lock(mutex_);
    std::erase_if(expected_,[now](const auto& entry){return entry.expires<=now;});
    expected.token=++sequence_; expected_.push_back(std::move(expected)); return sequence_;
}
bool DropProtection::contains(const std::string& world,const game::DroppedItem& drop) {
    const auto now=std::chrono::steady_clock::now();
    const std::lock_guard lock(mutex_);
    const auto key=std::pair{world,drop.uid};
    if(protected_.contains(key)) return true;
    std::erase_if(expected_,[now](const auto& entry){return entry.expires<=now;});
    if(!std::isfinite(drop.x)||!std::isfinite(drop.y)||drop.x<0||drop.y<0) return false;
    for(auto it=expected_.begin();it!=expected_.end();++it) {
        if(it->world!=world || it->item!=drop.itemId ||
            std::abs(std::floor(drop.x/32.0f)-it->x)>2 || std::abs(std::floor(drop.y/32.0f)-it->y)>1) continue;
        const auto old=it->before.find(drop.uid);
        const uint32_t before=old==it->before.end()?0:old->second;
        if(drop.count<=before || (it->count!=0 && drop.count-before!=it->count)) continue;
        protected_.insert(key); expected_.erase(it); return true;
    }
    return false;
}
void DropProtection::forget(const std::string& world,uint32_t uid) {
    const std::lock_guard lock(mutex_); protected_.erase({world,uid});
}
void DropProtection::cancel(uint64_t token) {
    const std::lock_guard lock(mutex_);
    std::erase_if(expected_,[token](const auto& entry){return entry.token==token;});
}
}
