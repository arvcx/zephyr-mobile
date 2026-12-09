#include "Bot/FleetState.hpp"

#include <algorithm>
#include <cstdlib>

#include "Game/World/World.hpp"

namespace zephyr::bot {

void FleetState::recordGeigerFind(std::span<const std::pair<uint16_t, uint32_t>> items) {
    const std::unique_lock lock(mutex_);
    ++geigerTotals_.finds;
    for (const auto& [id, count] : items) {
        if (count > 0) geigerTotals_.items[id] += count;
    }
}

GeigerTotals FleetState::geigerTotals() const {
    const std::shared_lock lock(mutex_);
    return geigerTotals_;
}

// ---------------------------------------------------------------------------
// AutomationConfig
// ---------------------------------------------------------------------------

void AutomationConfig::setEnabled(std::string module, bool on) {
    enabled_[std::move(module)] = on;
}

bool AutomationConfig::isEnabled(const std::string& module) const {
    const auto it = enabled_.find(module);
    return it != enabled_.end() && it->second;
}

bool AutomationConfig::isEnabledFor(const std::string& module, uint32_t botId) const {
    if (!isEnabled(module)) {
        return false;
    }
    const auto scope = scope_.find(module);
    if (scope == scope_.end()) {
        return true; // no scope = fleet-wide
    }
    return std::find(scope->second.begin(), scope->second.end(), botId) != scope->second.end();
}

void AutomationConfig::setScope(std::string module, std::vector<uint32_t> botIds) {
    scope_[std::move(module)] = std::move(botIds);
}

void AutomationConfig::clearScope(const std::string& module) { scope_.erase(module); }

void AutomationConfig::setParam(std::string module, std::string key, std::string value) {
    params_[std::move(module)][std::move(key)] = std::move(value);
}

std::string AutomationConfig::param(const std::string& module, const std::string& key,
                                    std::string fallback) const {
    const auto moduleIt = params_.find(module);
    if (moduleIt == params_.end()) {
        return fallback;
    }
    const auto keyIt = moduleIt->second.find(key);
    return keyIt == moduleIt->second.end() ? fallback : keyIt->second;
}

// ---------------------------------------------------------------------------
// FleetState
// ---------------------------------------------------------------------------

void FleetState::upsert(const FleetBotView& view) {
    std::unique_lock lock(mutex_);
    members_[view.id] = view;
}

void FleetState::erase(uint32_t id) {
    std::unique_lock lock(mutex_);
    members_.erase(id);
    // Every claim the bot held dies with it, so a reaped bot cannot hold a
    // target forever.
    for (auto it = claims_.begin(); it != claims_.end();) {
        it = it->second == id ? claims_.erase(it) : std::next(it);
    }
}

std::optional<FleetBotView> FleetState::get(uint32_t id) const {
    std::shared_lock lock(mutex_);
    const auto it = members_.find(id);
    return it == members_.end() ? std::nullopt : std::optional<FleetBotView>(it->second);
}

std::vector<FleetBotView> FleetState::snapshot() const {
    std::shared_lock lock(mutex_);
    std::vector<FleetBotView> out;
    out.reserve(members_.size());
    for (const auto& [id, view] : members_) {
        static_cast<void>(id);
        out.push_back(view);
    }
    return out;
}

std::vector<FleetBotView> FleetState::inWorld(std::string_view world) const {
    std::shared_lock lock(mutex_);
    std::vector<FleetBotView> out;
    for (const auto& [id, view] : members_) {
        static_cast<void>(id);
        if (view.inWorld && view.worldName == world) {
            out.push_back(view);
        }
    }
    return out;
}

size_t FleetState::size() const {
    std::shared_lock lock(mutex_);
    return members_.size();
}

bool FleetState::claim(const std::string& key, uint32_t botId) {
    std::unique_lock lock(mutex_);
    const auto it = claims_.find(key);
    if (it == claims_.end()) {
        claims_[key] = botId;
        return true;
    }
    return it->second == botId;
}

void FleetState::release(const std::string& key, uint32_t botId) {
    std::unique_lock lock(mutex_);
    const auto it = claims_.find(key);
    if (it != claims_.end() && it->second == botId) {
        claims_.erase(it);
    }
}

void FleetState::releaseAll(uint32_t botId) {
    std::unique_lock lock(mutex_);
    for (auto it = claims_.begin(); it != claims_.end();) {
        it = it->second == botId ? claims_.erase(it) : std::next(it);
    }
}

std::optional<uint32_t> FleetState::owner(const std::string& key) const {
    std::shared_lock lock(mutex_);
    const auto it = claims_.find(key);
    return it == claims_.end() ? std::nullopt : std::optional<uint32_t>(it->second);
}

void FleetState::expectProtectedDrop(std::string world, uint16_t item, int32_t x, int32_t y,
                                     std::span<const game::DroppedItem> before) {
    protectedDrops_.expect(std::move(world),item,x,y,before);
}

bool FleetState::isProtectedDrop(const std::string& world, const game::DroppedItem& drop) {
    return protectedDrops_.contains(world,drop);
}

void FleetState::forgetProtectedDrop(const std::string& world, uint32_t uid) {
    protectedDrops_.forget(world,uid);
}

void FleetState::upsertWorld(const FleetWorldShare& world) {
    std::unique_lock lock(mutex_);
    worlds_[world.name] = world;
}

std::optional<FleetWorldShare> FleetState::getWorld(const std::string& name) const {
    std::shared_lock lock(mutex_);
    const auto it = worlds_.find(name);
    return it == worlds_.end() ? std::nullopt : std::optional<FleetWorldShare>(it->second);
}

AutomationConfig FleetState::config() const {
    std::shared_lock lock(mutex_);
    return config_;
}

void FleetState::setConfig(AutomationConfig config) {
    std::unique_lock lock(mutex_);
    config_ = std::move(config);
}

std::string tileClaimKey(std::string_view world, int32_t x, int32_t y) {
    return "tile:" + std::string(world) + ':' + std::to_string(x) + ',' + std::to_string(y);
}

std::string objectClaimKey(std::string_view world, uint32_t uid) {
    return "obj:" + std::string(world) + ':' + std::to_string(uid);
}

} // namespace zephyr::bot
