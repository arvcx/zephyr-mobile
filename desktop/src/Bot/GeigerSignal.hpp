#pragma once

#include <cstdint>
#include <optional>

namespace zephyr::protocol { class GameUpdatePacket; }

namespace zephyr::bot {

enum class GeigerArea { Red, Yellow, Green, RapidGreen, Prize };

struct GeigerSignal {
    int32_t x;
    int32_t y;
    GeigerArea area;
    uint64_t atMs;
};

[[nodiscard]] const char* toString(GeigerArea area);
[[nodiscard]] std::optional<GeigerSignal> decodeGeigerSignal(
    const protocol::GameUpdatePacket& packet, uint64_t now);

} // namespace zephyr::bot
