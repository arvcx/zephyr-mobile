#pragma once

#include <algorithm>
#include <chrono>
#include <cstdint>

namespace zephyr::ui {

inline constexpr char kFrameLimitKey[] = "ui.frame_limit";
inline constexpr int kDefaultFrameLimit = 30;
inline constexpr int kMinFrameLimit = 15;
inline constexpr int kMaxFrameLimit = 144;
inline constexpr auto kForegroundPumpInterval = std::chrono::milliseconds(16);
inline constexpr auto kBackgroundPumpInterval = std::chrono::milliseconds(100);

[[nodiscard]] constexpr int clampFrameLimit(std::int64_t fps) noexcept {
    return static_cast<int>(std::clamp<std::int64_t>(fps, kMinFrameLimit, kMaxFrameLimit));
}

[[nodiscard]] constexpr auto frameInterval(std::int64_t fps, bool foreground) noexcept {
    return foreground ? std::chrono::duration<double>(1.0 / clampFrameLimit(fps))
                      : std::chrono::duration<double>(kBackgroundPumpInterval);
}

} // namespace zephyr::ui
