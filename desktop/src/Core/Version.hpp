#pragma once

// Zephyr version metadata. Kept in a single header so the engine, the UI and
// the packaging scripts all agree on the same values.

#ifndef ZEPHYR_VERSION_MAJOR
#define ZEPHYR_VERSION_MAJOR 1
#endif
#ifndef ZEPHYR_VERSION_MINOR
#define ZEPHYR_VERSION_MINOR 0
#endif
#ifndef ZEPHYR_VERSION_PATCH
#define ZEPHYR_VERSION_PATCH 6
#endif
#define ZEPHYR_STRINGIFY_IMPL(value) #value
#define ZEPHYR_STRINGIFY(value) ZEPHYR_STRINGIFY_IMPL(value)
#define ZEPHYR_VERSION_STRING ZEPHYR_STRINGIFY(ZEPHYR_VERSION_MAJOR) "." \
    ZEPHYR_STRINGIFY(ZEPHYR_VERSION_MINOR) "." ZEPHYR_STRINGIFY(ZEPHYR_VERSION_PATCH)
#define ZEPHYR_CHANNEL "development"
#define ZEPHYR_DISPLAY_NAME "Zephyr"
#define ZEPHYR_USER_AGENT "Zephyr/" ZEPHYR_VERSION_STRING

#ifndef RC_INVOKED
#include <cstdint>

namespace zephyr::core {

/// The community hub, drawn on the Settings page. The label is what the row
/// shows; the full URL goes in its tooltip (PRD V-6), the same shape the
/// Discord row uses.
inline constexpr const char* kHubLabel = "bit.ly/LuminousHub";
inline constexpr const char* kHubUrl = "https://bit.ly/LuminousHub";

} // namespace zephyr::core
#endif
