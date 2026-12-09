#pragma once

// Per bot world state.
//
// A BotWorld owns the parsed world plus the bookkeeping the automation layer
// needs: when it was last updated and how many updates it has seen. The world
// itself guards its tile array with a shared mutex, because the network thread
// writes it while the UI reads it.

#include <atomic>
#include <memory>
#include <string>

#include "Core/EventBus.hpp"
#include "Game/World/World.hpp"

namespace zephyr::bot {

using core::Status;

class BotWorld {
public:
    BotWorld() : world_(std::make_shared<game::World>()) {}
    explicit BotWorld(std::shared_ptr<game::World> world) : world_(std::move(world)) {}

    [[nodiscard]] game::World& world() { return *world_; }
    [[nodiscard]] const game::World& world() const { return *world_; }
    [[nodiscard]] std::shared_ptr<game::World> shared() const { return world_; }

    /// Hands the item database to the world so tile collision can be resolved.
    void setItems(const game::ItemDatabase* items) {
        if (world_) {
            world_->setItems(items);
        }
    }

    /// Replaces the world instance, e.g. after joining a different world.
    void reset(std::string name);

    /// Parses raw world data. Emits WorldEntered through the bus.
    Status parse(std::span<const uint8_t> data, core::EventBus* bus, uint32_t botId);

    /// Applies a tile update coming from the network.
    void applyTileUpdate(int32_t x, int32_t y, const game::Tile& tile);
    /// Announces an update the network thread applied to the world directly.
    [[nodiscard]] const std::string& name() const { return name_; }
    [[nodiscard]] bool loaded() const { return world_ && world_->loaded(); }
    [[nodiscard]] int32_t width() const { return world_ ? world_->width() : 0; }
    [[nodiscard]] int32_t height() const { return world_ ? world_->height() : 0; }
    [[nodiscard]] uint64_t updateCount() const { return updateCount_.load(); }

    /// Serialised world, used by the export command and the UI.
    /// the address of guarded storage with no lock, so a caller could read a
    /// tile while the network thread rewrote it. A copy under a shared guard is
    /// the only form this class exposes now.
    [[nodiscard]] game::Tile tile(int32_t x, int32_t y) const {
        if (!world_) {
            return {};
        }
        auto guard = world_->readGuard();
        if (const game::Tile* found = world_->tile(x, y); found != nullptr) {
            return *found;
        }
        return {};
    }
    [[nodiscard]] bool isWalkable(int32_t x, int32_t y) const {
        return world_ && world_->isWalkable(x, y);
    }
    [[nodiscard]] bool canTraverse(int32_t fromX, int32_t fromY, int32_t toX, int32_t toY) const {
        return world_ && world_->canTraverse(fromX, fromY, toX, toY);
    }

private:
    std::shared_ptr<game::World> world_;
    std::string name_;
    std::atomic<uint64_t> updateCount_{0};
};

} // namespace zephyr::bot
