#include "Bot/World/BotWorld.hpp"

#include "Bot/BotEvents.hpp"
#include "Core/Logger.hpp"

namespace zephyr::bot {

namespace {
constexpr const char* kSubsystem = "bot.world";
}

void BotWorld::reset(std::string name) {
    if (!world_) {
        world_ = std::make_shared<game::World>();
    }
    world_->reset();
    name_ = std::move(name);
    updateCount_.store(0);
}

Status BotWorld::parse(std::span<const uint8_t> data, core::EventBus* bus, uint32_t botId) {
    if (!world_) {
        world_ = std::make_shared<game::World>();
    }
    Status status = world_->parse(data);
    if (!status.isOk()) {
        LUM_WARN(kSubsystem, "world payload failed to parse: %s",
                 status.error().toString().c_str());
        return status;
    }
    name_ = world_->name();
    updateCount_.store(0);
    LUM_INFO(kSubsystem, "loaded world '%s' (%dx%d, %zu dropped item(s), weather %u/%u)",
             name_.c_str(), world_->width(), world_->height(), world_->droppedItemCount(),
             world_->baseWeather(), world_->currentWeather());
    if (bus != nullptr) {
        bus->publish(std::make_shared<BotWorldEvent>(core::EventType::WorldEntered, botId, name_,
                                                      world_->width(), world_->height()));
    }
    return Status::ok();
}

void BotWorld::applyTileUpdate(int32_t x, int32_t y, const game::Tile& tile) {
    if (!world_) {
        return;
    }
    world_->applyTileUpdate(x, y, tile);
    updateCount_.fetch_add(1);
}




} // namespace zephyr::bot
