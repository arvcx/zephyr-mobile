#include <string_view>
#include "Bot/ActionPacer.hpp"

#include <random>

#include "Core/Error.hpp"

namespace zephyr::bot {

using core::Error;
using core::ErrorCode;
using core::Result;

const char* toString(ActionKind kind) noexcept {
    switch (kind) {
    case ActionKind::Walk: return "walk";
    case ActionKind::Tile: return "tile";
    case ActionKind::Chat: return "chat";
    case ActionKind::Inventory: return "inventory";
    case ActionKind::Warp: return "warp";
    case ActionKind::Dialog: return "dialog";
    case ActionKind::Count: break;
    }
    return "unknown";
}

Result<ActionKind> actionKindFromString(std::string_view value) {
    for (uint8_t i = 0; i < static_cast<uint8_t>(ActionKind::Count); ++i) {
        const auto kind = static_cast<ActionKind>(i);
        if (value == toString(kind)) {
            return kind;
        }
    }
    return Error(ErrorCode::INVALID_ARGUMENT, "unknown action kind: " + std::string(value))
        .with("value", std::string(value));
}

void ActionPacer::seedFromEntropy() noexcept {
    std::random_device device;
    const uint64_t seed = (static_cast<uint64_t>(device()) << 32) ^ device();
    // A zero state is the one xorshift64 cannot escape, and every bot seeding
    // itself from the same constant would emit the same jitter sequence, which
    // is the exact failure this class exists to prevent.
    rng_ = seed != 0 ? seed : 0x9E3779B97F4A7C15ULL;
}

void ActionPacer::setSeedForTesting(uint64_t seed) {
    const std::lock_guard lock(mutex_);
    rng_ = seed != 0 ? seed : 0x9E3779B97F4A7C15ULL;
}

uint64_t ActionPacer::nextRandom() noexcept {
    rng_ ^= rng_ >> 12;
    rng_ ^= rng_ << 25;
    rng_ ^= rng_ >> 27;
    return rng_ * 0x2545F4914F6CDD1DULL;
}

uint32_t ActionPacer::baseMs(ActionKind kind) const noexcept {
    switch (kind) {
    case ActionKind::Walk: return settings_.walkMs;
    case ActionKind::Tile: return settings_.tileMs;
    case ActionKind::Chat: return settings_.chatMs;
    case ActionKind::Inventory: return settings_.inventoryMs;
    case ActionKind::Warp: return settings_.warpMs;
    case ActionKind::Dialog: return 125;
    case ActionKind::Count: break;
    }
    return settings_.tileMs;
}

bool ActionPacer::allow(ActionKind kind, uint64_t now) {
    const std::lock_guard lock(mutex_);
    const size_t index = static_cast<size_t>(kind);
    if (now < readyAt_[index]) {
        ++refused_;
        return false;
    }
    const uint32_t jitter =
        settings_.jitterMs == 0 ? 0 : static_cast<uint32_t>(nextRandom() % (settings_.jitterMs + 1));
    lastDelayMs_ = baseMs(kind) + jitter;
    // readyAt is monotonic by construction: `now` is only ever >= the old value
    // once we get here, because the early return above covered the other case.
    readyAt_[index] = now + lastDelayMs_;
    ++allowed_;
    return true;
}

void ActionPacer::reset(uint64_t now) {
    const std::lock_guard lock(mutex_);
    readyAt_.fill(0);
    lastDelayMs_ = 0;
    (void)now;
}

core::JsonValue ActionPacer::toJson(const Settings& settings) {
    core::JsonValue root = core::JsonValue::object();
    root.set("walk_ms", static_cast<int64_t>(settings.walkMs));
    root.set("tile_ms", static_cast<int64_t>(settings.tileMs));
    root.set("chat_ms", static_cast<int64_t>(settings.chatMs));
    root.set("inventory_ms", static_cast<int64_t>(settings.inventoryMs));
    root.set("warp_ms", static_cast<int64_t>(settings.warpMs));
    root.set("jitter_ms", static_cast<int64_t>(settings.jitterMs));
    return root;
}

ActionPacer::Settings ActionPacer::settingsFromJson(const core::JsonValue& value) {
    Settings settings;
    settings.walkMs = static_cast<uint32_t>(value.getInt("walk_ms", settings.walkMs));
    settings.tileMs = static_cast<uint32_t>(value.getInt("tile_ms", settings.tileMs));
    settings.chatMs = static_cast<uint32_t>(value.getInt("chat_ms", settings.chatMs));
    settings.inventoryMs = static_cast<uint32_t>(value.getInt("inventory_ms", settings.inventoryMs));
    settings.warpMs = static_cast<uint32_t>(value.getInt("warp_ms", settings.warpMs));
    settings.jitterMs = static_cast<uint32_t>(value.getInt("jitter_ms", settings.jitterMs));
    return settings;
}

} // namespace zephyr::bot
