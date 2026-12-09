#include "Game/World/WeatherType.hpp"

#include <array>
#include <string_view>

namespace zephyr::game {

namespace {

/// The client's own `WeatherType`, in enum order, which is also the wire order.
/// Source: the game's enum as replicated for a world-file tool (`WeatherType`,
/// 0..78, `#[repr(u16)]`, positional). Reading it positionally is the whole
/// point -- the ids are the wire values, not a chosen ordering.
constexpr std::array<std::string_view, kWeatherTypeCount> kWeatherNames = {
    "Default",
    "Sunset",
    "Night",
    "Desert",
    "Sunny",
    "RainyCity",
    "Harvest",
    "Mars",
    "Spooky",
    "Maw",
    "Blank",
    "Snowy",
    "Growch",
    "GrowchHappy",
    "Undersea",
    "Warp",
    "Comet",
    "Comet2",
    "Party",
    "Pineapple",
    "SnowyNight",
    "Spring",
    "Wolf",
    "NotInitialized",
    "PurpleHaze",
    "FireHaze",
    "GreenHaze",
    "AquaHaze",
    "CustomHaze",
    "CustomItems",
    "Pagoda",
    "Apocalypse",
    "Jungle",
    "BalloonWarz",
    "Background",
    "Autumn",
    "Hearth",
    "StPatricks",
    "IceAge",
    "Volcano",
    "FloatingIslands",
    "Mascot",
    "DigitalRain",
    "MonoChrome",
    "Treasure",
    "Surgery",
    "Bountiful",
    "Meteor",
    "Stars",
    "Ascended",
    "Destroyed",
    "GrowtopiaSign",
    "Dungeon",
    "LegendaryCity",
    "BloodDragon",
    "PopCity",
    "Anzu",
    "TmntCity",
    "RadCity",
    "Plaze",
    "Nebula",
    "ProtoStar",
    "DarkMountains",
    "Ac15",
    "MountGrowMore",
    "CrackInReality",
    "LnyNian",
    "RaymanLock",
    "Steampunk",
    "RealmOfSpirits",
    "Blackhole",
    "Gems",
    "HolidayHaven",
    "FenyxLock",
    "EnchantedLock",
    "RoyalEnchantedLock",
    "NeptunesAtlantis",
    "PinuskiPetalPerfectHaven",
    "Candyland",
};

struct TintEntry {
    uint16_t weather;
    /// 0xRRGGBB, sRGB.
    uint32_t top;
    uint32_t horizon;
};

/// Tints for the weathers whose *names* describe a colour or a light condition.
/// The gradient is a backdrop, not the retail renderer: see the header. Ids not
/// listed here are deliberately absent -- an unnamed sky would be a guess, and a
/// guessed sky is worse than the black the client draws for an empty tile.
constexpr std::array<TintEntry, 26> kWeatherTints = {{
    {1, 0x2A2148, 0xE08A46},   // Sunset
    {2, 0x05060F, 0x18203C},   // Night
    {3, 0x6FA6CC, 0xEBD8AE},   // Desert
    {4, 0x2C79C0, 0xBFE4F6},   // Sunny
    {5, 0x2A3138, 0x5E6A74},   // RainyCity
    {7, 0x3A1712, 0xC2693C},   // Mars
    {8, 0x120A20, 0x3C2358},   // Spooky
    {11, 0x9CB4CD, 0xECF3FA},  // Snowy
    {14, 0x02161F, 0x14708E},  // Undersea
    {20, 0x060B17, 0x2A3A5C},  // SnowyNight
    {24, 0x2A1040, 0x7E44B4},  // PurpleHaze
    {25, 0x3C1206, 0xC4462A},  // FireHaze
    {26, 0x062410, 0x2F7C3B},  // GreenHaze
    {27, 0x04222A, 0x2AA2AA},  // AquaHaze
    {31, 0x2A0A0A, 0xB4462A},  // Apocalypse
    {38, 0x0A2A3A, 0xA8DCF0},  // IceAge
    {39, 0x1A0604, 0xE0441A},  // Volcano
    {42, 0x00120A, 0x0A6A3A},  // DigitalRain
    {43, 0x101012, 0x6C6C72},  // MonoChrome
    {47, 0x1A0A0A, 0xC2522A},  // Meteor
    {48, 0x05060F, 0x1C1C3E},  // Stars
    {60, 0x0A0620, 0x6C2C9C},  // Nebula
    {61, 0x0A0A24, 0x4C5CB2},  // ProtoStar
    {62, 0x08080C, 0x2C2C38},  // DarkMountains
    {65, 0x0A0014, 0x8C2CD2},  // CrackInReality
    {70, 0x000000, 0x2C0A2C},  // Blackhole
}};

constexpr float channel(uint32_t value) {
    return static_cast<float>(value & 0xFFu) / 255.0f;
}

} // namespace

std::string weatherTypeName(uint16_t weather) {
    if (weather < kWeatherTypeCount) {
        return std::string(kWeatherNames[weather]);
    }
    return "weather " + std::to_string(weather);
}

bool isKnownWeather(uint16_t weather) {
    return weather < kWeatherTypeCount;
}

WeatherTint weatherTint(uint16_t base, uint16_t current) {
    const uint16_t effective = current != 0 ? current : base;
    for (const TintEntry& entry : kWeatherTints) {
        if (entry.weather != effective) {
            continue;
        }
        WeatherTint tint;
        tint.valid = true;
        tint.top[0] = channel(entry.top >> 16);
        tint.top[1] = channel(entry.top >> 8);
        tint.top[2] = channel(entry.top);
        tint.horizon[0] = channel(entry.horizon >> 16);
        tint.horizon[1] = channel(entry.horizon >> 8);
        tint.horizon[2] = channel(entry.horizon);
        return tint;
    }
    return WeatherTint{};
}

} // namespace zephyr::game
