#pragma once

// Frame level packet: a 32 bit outer message type followed by its payload.
//
// Layout on the wire:
//
//   uint32  outer message type (see netid)
//   ...     payload, whose shape the message type determines
//
// There is deliberately no length prefix. ENet is a datagram protocol, so
// message boundaries are preserved by the transport, and the payload is already
// self delimiting once the type is known: a variant list counts its own
// entries, a string carries a u32 length, text is NUL terminated, and a game
// update packet declares its extra data size at a fixed offset. That is how
// both references read it: GrowNest dispatches on the leading u32 and then hands
// the remainder to a type specific parser, and GTPS writes the same u32 at
// offset 0.
//
// The earlier Zephyr framing ("u32 length, u16 net id, u8 flags") was
// invented. Nothing the game sends matches it, which is why no session ever
// established.

#include <cstdint>
#include <span>
#include <string>
#include <vector>

#include "Core/Error.hpp"
#include "Protocol/PacketTypes.hpp"
#include "Protocol/Serialization.hpp"
#include "Protocol/VariantList.hpp"

namespace zephyr::protocol {

class GamePacket {
public:
    GamePacket() = default;
    GamePacket(NetId type, std::vector<uint8_t> payload) : type_(type), payload_(std::move(payload)) {}

    [[nodiscard]] NetId netId() const noexcept { return type_; }
    void setNetId(NetId id) noexcept { type_ = id; }

    [[nodiscard]] const std::vector<uint8_t>& payload() const noexcept { return payload_; }
    [[nodiscard]] std::vector<uint8_t>& payload() noexcept { return payload_; }
    void setPayload(std::vector<uint8_t> value) { payload_ = std::move(value); }
    [[nodiscard]] size_t size() const noexcept { return payload_.size(); }
    [[nodiscard]] bool empty() const noexcept { return payload_.empty(); }

    /// Serialised variant payload, for the types that carry one.
    [[nodiscard]] Result<VariantList> asVariantList() const;
    Status setVariantList(const VariantList& list);

    /// The NUL terminated text of a text, game message or track frame, with the
    /// terminator and anything after it stripped.
    [[nodiscard]] std::string asText() const;
    static GamePacket makeText(NetId type, std::string_view body);

    /// Wire frame including the leading message type.
    [[nodiscard]] std::vector<uint8_t> serialize() const;

    /// Parses a complete frame (message type included).
    static Result<GamePacket> parse(std::span<const uint8_t> frame);

    /// Builds a frame from a type and a payload that has already been encoded.
    static GamePacket fromPayload(NetId type, std::span<const uint8_t> payload);

    /// Incremental de-framer for byte streams (the TCP proxy).
    ///
    /// ENet hands over whole datagrams, so a bot connection never needs this;
    /// a TCP peer does, because the payload is only self delimiting once the
    /// type has been read. Bytes that could not be parsed are skipped one at a
    /// time so a single corrupt frame does not cost the whole buffer;
    /// dropped() counts them.
    class Deframer {
    public:
        void append(std::span<const uint8_t> data);
        [[nodiscard]] bool next(GamePacket& out);
        /// Bytes received but not yet consumed.
        [[nodiscard]] size_t buffered() const noexcept { return buffer_.size() - offset_; }
        void clear() noexcept {
            buffer_.clear();
            offset_ = 0;
            resync_ = false;
        }
        [[nodiscard]] uint64_t dropped() const noexcept { return dropped_; }

    private:
        std::vector<uint8_t> buffer_;
        size_t offset_ = 0;
        uint64_t dropped_ = 0;
        /// Set after a parse failure: headers are only trusted when complete.
        bool resync_ = false;
    };

    [[nodiscard]] std::string describe() const;

private:
    NetId type_ = 0;
    std::vector<uint8_t> payload_;
};

} // namespace zephyr::protocol
