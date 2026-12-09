#pragma once

#include <optional>

#include "Bot/Bot.hpp"

namespace zephyr::bot {

struct BotSettingsPreset {
    struct Collect {
        BotConfig::AutoFarmSettings settings;
        int32_t radius;
    };
    struct Pacing {
        ActionPacer::Settings actions;
        uint32_t punchMs;
        uint32_t placeMs;
    };

    std::optional<Collect> collect;
    std::optional<bool> tutorial;
    std::optional<bool> enterPortals;
    std::optional<bool> acceptLockAccess;
    std::optional<Pacing> pacing;

    [[nodiscard]] static BotSettingsPreset fromConfig(const BotConfig& config);
    [[nodiscard]] static core::Result<BotSettingsPreset> fromJson(const core::JsonValue& root);
    [[nodiscard]] core::JsonValue toJson() const;
    [[nodiscard]] bool empty() const;
    void applyTo(BotConfig& config) const;
};

} // namespace zephyr::bot
