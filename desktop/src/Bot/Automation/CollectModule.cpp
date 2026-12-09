#include "Bot/Automation/CollectModule.hpp"

#include "Bot/Bot.hpp"
#include "Bot/BotActions.hpp"
#include "Bot/Automation/AutomationManager.hpp"
#include "Bot/World/BotWorld.hpp"
#include "Game/World/World.hpp"

namespace zephyr::bot {

namespace {
/// How far from the bot a drop may be before it is left to another bot. Keeping
/// it modest is what makes the fleet spread out instead of stacking.
constexpr int32_t kMaxTileDistance = 40;
} // namespace

void CollectModule::tick(Bot& bot, FleetState& fleet) {
    if (!bot.hasWorld()) {
        return;
    }
    if (bot.automationOwnsCollection()) return;
    const game::Player* self = bot.localPlayer();
    if (self == nullptr) {
        return;
    }
    const std::string worldName = bot.world().name();
    const game::World& world = bot.world().world();
    const std::vector<game::DroppedItem> drops = world.droppedItems();

    // One drop per tick: the pacer gates the next action anyway, and choosing one
    // keeps the tick short. The drop is picked by the fleet, not by this bot in
    // isolation: a claim is taken before walking, so two bots never target the
    // same object.
    for (const game::DroppedItem& drop : drops) {
        if (drop.itemId == 0 || bot.isProtectedDrop(drop)) {
            continue;
        }
        const int32_t dx = drop.tileX() - self->x;
        const int32_t dy = drop.tileY() - self->y;
        if (dx * dx + dy * dy > kMaxTileDistance * kMaxTileDistance) {
            continue;
        }

        const std::string key = objectClaimKey(worldName, drop.uid);
        if (!fleet.claim(key, bot.id())) {
            continue; // another bot owns this one
        }

        // Walk onto it if not already there; the walk itself collects a drop you
        // stand on, and collectObject is the explicit pickup.
        if (dx == 0 && dy == 0) {
            static_cast<void>(bot.collectObject(drop.x, drop.y, drop.uid));
        } else {
            const core::Status status = bot.walkTo(drop.tileX(), drop.tileY());
            if (!status.isOk() && !pacedOut(status)) {
                // Unreachable: release so another bot may try.
                fleet.release(key, bot.id());
            }
        }
        return;
    }
}

} // namespace zephyr::bot
