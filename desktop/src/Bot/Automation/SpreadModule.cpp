#include "Bot/Automation/SpreadModule.hpp"

#include "Bot/Bot.hpp"
#include "Bot/BotActions.hpp"
#include "Bot/World/BotWorld.hpp"

namespace zephyr::bot {

namespace {

/// The four neighbours, tried in a fixed order so two bots stepping at once do
/// not chase each other in a circle.
constexpr int8_t kOffsets[4][2] = {{1, 0}, {-1, 0}, {0, 1}, {0, -1}};

} // namespace

void SpreadModule::tick(Bot& bot, FleetState& fleet) {
    if (!bot.hasWorld()) {
        return;
    }
    const game::Player* self = bot.localPlayer();
    if (self == nullptr) {
        return;
    }
    const std::string worldName = bot.world().name();

    // Who else is on this tile? Only a same-tile conflict matters.
    bool occupied = false;
    for (const FleetBotView& peer : fleet.inWorld(worldName)) {
        if (peer.id == bot.id()) {
            continue;
        }
        if (peer.x == self->x && peer.y == self->y) {
            occupied = true;
            break;
        }
    }
    if (!occupied) {
        return;
    }

    // The higher id yields, so exactly one of a pair moves and they cannot both
    // step and swap forever.
    for (const FleetBotView& peer : fleet.inWorld(worldName)) {
        if (peer.id != bot.id() && peer.x == self->x && peer.y == self->y && peer.id < bot.id()) {
            return; // the lower-id bot stays; this one waits for the next pass
        }
    }

    for (const auto& offset : kOffsets) {
        const int32_t nx = self->x + offset[0];
        const int32_t ny = self->y + offset[1];
        if (!bot.world().canTraverse(self->x, self->y, nx, ny)) {
            continue;
        }
        const core::Status status = bot.moveTo(nx, ny);
        if (status.isOk() || pacedOut(status)) {
            return; // moved, or paced and will retry next tick
        }
    }
}

} // namespace zephyr::bot
