#include "Protocol/GamePacket.hpp"

#include <algorithm>
#include <cstring>

namespace zephyr::protocol {

namespace {
constexpr size_t kTypeSize = sizeof(uint32_t);

/// Total frame size for a given outer type, or 0 when more bytes are needed.
///
/// Without a length prefix the payload has to be measured, and the measurement
/// depends on the type:
///
///   * 4 GameUpdatePacket declares its own extra data size at offset 52 of its
///     56 byte header, so the total is 56 + extraDataSize (AGENTS.md 5.5).
///   * 2, 3 and 6 are NUL terminated text.
///   * 1 is a variant list, which counts its own entries.
///
/// Returns 0 for "not enough bytes yet" and `kBadFrame` for "these bytes cannot
/// be the start of a frame", which is what lets the de-framer resynchronise.
constexpr uint32_t kBadFrame = UINT32_MAX;

size_t measure(NetId type, std::span<const uint8_t> body) {
    switch (type) {
    case netid::GameUpdatePacket: {
        if (body.size() < 56) {
            return 0;
        }
        uint32_t extra = 0;
        std::memcpy(&extra, body.data() + 52, sizeof(extra));
        const uint64_t total = 56ull + extra;
        // The declared size is attacker controlled, so it is bounded before it
        // is used to size anything.
        if (total > kMaxPacketSize) {
            return kBadFrame;
        }
        if (body.size() < total) {
            return 0;
        }
        return static_cast<size_t>(total);
    }
    case netid::Text:
    case netid::GameMessage:
    case netid::Track: {
        const auto* nul = static_cast<const uint8_t*>(
            std::memchr(body.data(), 0, body.size()));
        return nul != nullptr ? static_cast<size_t>(nul - body.data()) + 1 : 0;
    }
    case netid::ServerHello: {
        // A variant list is self delimiting but there is no cheap way to walk
        // it twice, so the frame is taken as everything currently available.
        // On a TCP stream this means one ServerHello per read, which is
        // acceptable: the server sends exactly one, once, right after connect.
        return body.empty() ? 0 : body.size();
    }
    default:
        // An unrecognised type has no known payload shape, so on a byte stream
        // its length cannot be determined and the frame cannot be measured.
        // Reporting it as unframeable lets the de-framer resynchronise on the
        // next real one. On a datagram there is no ambiguity, which is why the
        // bot connection can pass such a packet through untouched while the TCP
        // proxy cannot.
        return kBadFrame;
    }
}
} // namespace

Result<VariantList> GamePacket::asVariantList() const {
    ByteReader reader(payload_);
    return VariantList::parse(reader);
}

Status GamePacket::setVariantList(const VariantList& list) {
    const auto valid = list.validateForWire();
    if (!valid.isOk()) return valid;
    ByteWriter writer;
    list.serialize(writer);
    if (writer.size() > kMaxPacketSize) {
        return Error(core::ErrorCode::PACKET_TOO_LARGE, "variant payload exceeds the packet size limit");
    }
    payload_ = writer.take();
    return Status::ok();
}

std::string GamePacket::asText() const {
    // An empty payload has a null data() and memchr takes a non-null pointer even
    // with a zero length, which UBSan flags and the repo's sanitizer pass treats
    // as a defect. A zero-length Text frame is something the wire can deliver.
    if (payload_.empty()) {
        return {};
    }
    const auto* nul = static_cast<const uint8_t*>(std::memchr(payload_.data(), 0, payload_.size()));
    const size_t length = nul != nullptr ? static_cast<size_t>(nul - payload_.data()) : payload_.size();
    return std::string(reinterpret_cast<const char*>(payload_.data()), length);
}

GamePacket GamePacket::makeText(NetId type, std::string_view body) {
    std::vector<uint8_t> payload(body.begin(), body.end());
    payload.push_back(0);  // the game NUL terminates its text
    return GamePacket(type, std::move(payload));
}

std::vector<uint8_t> GamePacket::serialize() const {
    ByteWriter writer;
    writer.writeU32(type_);
    writer.writeBytes(payload_);
    return writer.take();
}

GamePacket GamePacket::fromPayload(NetId type, std::span<const uint8_t> payload) {
    return GamePacket(type, std::vector<uint8_t>(payload.begin(), payload.end()));
}

Result<GamePacket> GamePacket::parse(std::span<const uint8_t> frame) {
    if (frame.size() < kTypeSize) {
        return Error(core::ErrorCode::PACKET_TRUNCATED, "frame is smaller than the message type")
            .with("size", std::to_string(frame.size()));
    }
    NetId type = 0;
    std::memcpy(&type, frame.data(), sizeof(type));
    return GamePacket(type, std::vector<uint8_t>(frame.begin() + static_cast<ptrdiff_t>(kTypeSize),
                                                 frame.end()));
}

// ---------------------------------------------------------------------------
// Deframer
// ---------------------------------------------------------------------------

void GamePacket::Deframer::append(std::span<const uint8_t> data) {
    if (offset_ > 0 && offset_ == buffer_.size()) {
        buffer_.clear();
        offset_ = 0;
    } else if (offset_ > 4096) {
        buffer_.erase(buffer_.begin(), buffer_.begin() + static_cast<ptrdiff_t>(offset_));
        offset_ = 0;
    }
    buffer_.insert(buffer_.end(), data.begin(), data.end());
}

bool GamePacket::Deframer::next(GamePacket& out) {
    while (true) {
        if (offset_ == buffer_.size()) {
            // Everything buffered was garbage: start from a clean state so the
            // next frame is trusted again.
            buffer_.clear();
            offset_ = 0;
            resync_ = false;
            return false;
        }
        const size_t available = buffer_.size() - offset_;
        if (available < kTypeSize) {
            return false;
        }
        const auto* cursor = buffer_.data() + offset_;
        NetId type = 0;
        std::memcpy(&type, cursor, sizeof(type));

        const size_t bodySize = measure(type, std::span<const uint8_t>(cursor + kTypeSize,
                                                                        available - kTypeSize));
        if (bodySize == kBadFrame) {
            // These bytes cannot be the start of a frame. Resynchronise one byte
            // at a time so a single bad length cannot discard the frames that
            // follow it, and report the skipped bytes to the caller.
            ++dropped_;
            ++offset_;
            resync_ = true;
            continue;
        }
        if (bodySize == 0) {
            if (resync_ && available >= kMaxPacketSize) {
                // While resynchronising a frame is only trustworthy when it is
                // already complete, so give up on a header that never completes
                // rather than stalling forever.
                ++dropped_;
                ++offset_;
                continue;
            }
            return false;
        }

        const size_t frameSize = kTypeSize + bodySize;
        Result<GamePacket> parsed = GamePacket::parse(std::span<const uint8_t>(cursor, frameSize));
        if (parsed.hasError()) {
            ++dropped_;
            offset_ += frameSize;
            resync_ = true;
            continue;
        }
        out = parsed.value();
        offset_ += frameSize;
        resync_ = false;
        return true;
    }
}

std::string GamePacket::describe() const {
    std::string text = netIdName(type_);
    text += " (";
    text += std::to_string(type_);
    text += ", ";
    text += std::to_string(payload_.size());
    text += " bytes";
    text += ')';
    return text;
}

} // namespace zephyr::protocol
