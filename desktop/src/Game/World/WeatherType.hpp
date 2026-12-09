#pragma once

// Weather identifiers, and the backdrop sky they imply.
//
// Every world blob ends with two weather ids (`baseWeather`, `currentWeather`).
// The client turns those into its own `WeatherType` names and, for some ids,
// into a multi-layer art renderer under
// `<install>\cache\GameData\WeatherRenderers\`, referenced from
// `<RenderRules><RenderBackground>` (scaled to the screen, behind the tiles).
//
// **That art mapping is not available to this client.** The cache on this
// machine holds only two per-world custom renderers (BedawangNala,
// ConcertLights), the 864 `bg_*.rttex` files carry no id metadata, and
// `GameplayFeaturesConfig.yaml` / the item renderers say nothing about weather.
// So this file does the honest half of the job:
//
//   * the ids and their names, which the game's own enum defines, so the UI can
//     say which weather a world is in instead of printing a bare number;
//   * a small documented *tint* -- two sRGB stops -- for the ids whose names
//     state a colour or a light condition (Sunset, Night, Nebula, Volcano, ...).
//     It is used as a vertical backdrop gradient and is an approximation, never
//     a claim to be the retail art.
//
// Ids this file has no tint for answer `valid == false`; the caller draws its
// own backdrop (black) rather than guessing at a colour.

#include <cstdint>
#include <string>

namespace zephyr::game {

/// Highest id the client's own `WeatherType` enum defines (Candyland). Anything
/// above it is a weather this build has no name for.
inline constexpr uint16_t kWeatherTypeCount = 79;

/// The game's name for a weather id: `"Sunset"`, `"Nebula"`, `"Default"`. An id
/// above `kWeatherTypeCount` answers `"weather 91"`, so a caller can always
/// print something truthful.
std::string weatherTypeName(uint16_t weather);

/// True when the id is one the client's enum defines.
bool isKnownWeather(uint16_t weather);

/// A vertical two-stop sky: `top` at the top of the canvas, `horizon` at the
/// bottom, both sRGB in [0,1]. `valid` is false when this build has no tint for
/// the id; the caller must then use its own backdrop instead of inventing one.
struct WeatherTint {
    bool valid = false;
    float top[3] = {0.0f, 0.0f, 0.0f};
    float horizon[3] = {0.0f, 0.0f, 0.0f};
};

/// The tint for a world whose base and current weather are these ids. The
/// current id wins when it is not 0, because that is the one in effect; a world
/// reporting `current == 0` keeps its base weather.
WeatherTint weatherTint(uint16_t base, uint16_t current);

} // namespace zephyr::game
