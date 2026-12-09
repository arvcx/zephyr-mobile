// Shared test helper: builds a world payload by hand in the game's real wire
// format, so the parser is exercised against the wire instead of against its
// own serialiser (AGENTS.md §5.4). Extracted from GameTests.cpp when the
// scripting suite needed a world for a bot fixture.

#pragma once

#include "Game/World/World.hpp"
#include "Protocol/Serialization.hpp"

#include <span>
#include <stdint.h>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace zephyr::testing {

/// Builds a world payload by hand so the parser is exercised against the real
/// wire format instead of against its own serialiser.
///
///   u16 version, u32 flags, u16 nameLen + name, u32 width, u32 height,
///   u32 tileCount, 5 reserved bytes, tiles, 12 reserved bytes,
///   u32 objectCount, u32 lastUid, objects, weather
struct WorldBuilder {
    protocol::ByteWriter writer;
    std::string name;
    int32_t width = 0;
    int32_t height = 0;

    void begin(std::string worldName, int32_t w, int32_t h, uint32_t tileCount, uint16_t version = 0x19) {
        name = std::move(worldName);
        width = w;
        height = h;
        writer.writeU16(version);
        writer.writeU32(0);   // world flags
        writer.writeU16(static_cast<uint16_t>(name.size()));
        writer.writeBytes(name.data(), name.size());
        writer.writeU32(static_cast<uint32_t>(w));
        writer.writeU32(static_cast<uint32_t>(h));
        writer.writeU32(tileCount);
        for (int i = 0; i < 5; ++i) {
            writer.writeU8(0);
        }
    }

    /// One tile in the real layout. `extraKind` below zero means no object.
    static void tile(protocol::ByteWriter& out, uint16_t foreground, uint16_t background,
                     uint16_t parent, uint16_t flags, int extraKind = -1,
                     std::string_view signText = {}, uint32_t seedAge = 0,
                     uint32_t lockOwner = 4242, std::span<const int32_t> lockAccess = {}) {
        out.writeU16(foreground);
        out.writeU16(background);
        out.writeU16(parent);
        uint16_t effective = flags;
        if (extraKind >= 0) {
            effective |= game::tileFlags::kHasExtraData;
        }
        out.writeU16(effective);
        if ((effective & game::tileFlags::kHasParent) != 0) {
            out.writeU16(parent); // the record repeats the parent index
        }
        if (extraKind < 0) {
            return;
        }
        out.writeU8(static_cast<uint8_t>(extraKind));
        switch (extraKind) {
        case game::tileExtra::kSign:
            out.writeU16(static_cast<uint16_t>(signText.size()));
            out.writeBytes(signText.data(), signText.size());
            out.writeU32(0xFFFFFFFFu);
            break;
        case game::tileExtra::kLock:
            out.writeU8(0);                    // settings
            out.writeU32(lockOwner);           // owner uid
            out.writeU32(static_cast<uint32_t>(lockAccess.size()));
            for (int32_t granted : lockAccess) {
                out.writeI32(granted);
            }
            out.writeU32(10);        // minimum level
            out.writeU32(0);         // world timer
            break;
        case game::tileExtra::kDoor:
            out.writeU16(0); // empty label
            out.writeU8(0);
            break;
        case game::tileExtra::kSeed:
            out.writeU32(seedAge);
            out.writeU8(0);
            break;
        default:
            break;
        }
    }

    /// Closes the payload with an empty dropped item list and no weather.
    std::vector<uint8_t> finish() {
        for (int i = 0; i < 12; ++i) {
            writer.writeU8(0);
        }
        writer.writeU32(0); // object count
        writer.writeU32(0); // last dropped uid
        writer.writeU16(0); // base weather
        writer.writeU16(0); // reserved
        writer.writeU16(0); // current weather
        return writer.take();
    }
};

} // namespace zephyr::testing
