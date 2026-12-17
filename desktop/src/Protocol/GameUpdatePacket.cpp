#include "Protocol/GameUpdatePacket.hpp"

#include <algorithm>
#include <cmath>
#include <cstdlib>
#include <sstream>

namespace zephyr::protocol {

namespace {

/// Header size in bytes: everything before the extra data block.
constexpr size_t kHeaderSize = 56;

std::string_view trim(std::string_view text) {
    size_t first = 0;
    while (first < text.size() && (text[first] == ' ' || text[first] == '\t' || text[first] == '\r')) {
        ++first;
    }
    size_t last = text.size();
    while (last > first && (text[last - 1] == ' ' || text[last - 1] == '\t' || text[last - 1] == '\r')) {
        --last;
    }
    return text.substr(first, last - first);
}

/// `trim` with newlines as well: a chat line is read out of one pipe map value,
/// and the split leaves its trailing newline in place.
std::string_view trimChat(std::string_view text) {
    const auto space = [](char c) {
        return c == ' ' || c == '\t' || c == '\r' || c == '\n';
    };
    size_t first = 0;
    while (first < text.size() && space(text[first])) {
        ++first;
    }
    size_t last = text.size();
    while (last > first && space(text[last - 1])) {
        --last;
    }
    return text.substr(first, last - first);
}

[[clang::annotate("obf: mba(prob=40)")]]
std::vector<uint8_t> encodeVariantList(const VariantList& list) {
    ByteWriter writer;
    list.serialize(writer);
    return writer.take();
}

} // namespace

const char* packetType::name(uint8_t value) noexcept {
    switch (value) {
    case kState: return "STATE";
    case kCallFunction: return "CALL_FUNCTION";
    case kUpdateStatus: return "UPDATE_STATUS";
    case kTileChangeRequest: return "TILE_CHANGE_REQUEST";
    case kMapData: return "SEND_MAP_DATA";
    case kTileUpdate: return "SEND_TILE_UPDATE_DATA";
    case kTileUpdateMultiple: return "SEND_TILE_UPDATE_DATA_MULTIPLE";
    case kTileActivateRequest: return "TILE_ACTIVATE_REQUEST";
    case kTileApplyDamage: return "TILE_APPLY_DAMAGE";
    case kSendInventoryState: return "SEND_INVENTORY_STATE";
    case kItemActivateRequest: return "ITEM_ACTIVATE_REQUEST";
    case kItemActivateObjectRequest: return "ITEM_ACTIVATE_OBJECT_REQUEST";
    case kTileTreeState: return "SEND_TILE_TREE_STATE";
    case kModifyItemInventory: return "MODIFY_ITEM_INVENTORY";
    case kItemChangeObject: return "ITEM_CHANGE_OBJECT";
    case kSendLock: return "SEND_LOCK";
    case kSendItemDatabaseData: return "SEND_ITEM_DATABASE_DATA";
    case kSendParticleEffect: return "SEND_PARTICLE_EFFECT";
    case kSetIconState: return "SET_ICON_STATE";
    case kItemEffect: return "ITEM_EFFECT";
    case kSetCharacterState: return "SET_CHARACTER_STATE";
    case kPingReply: return "PING_REPLY";
    case kPingRequest: return "PING_REQUEST";
    case kGotPunched: return "GOT_PUNCHED";
    case kAppCheckResponse: return "APP_CHECK_RESPONSE";
    case kAppIntegrityFail: return "APP_INTEGRITY_FAIL";
    case kDisconnect: return "DISCONNECT";
    case kBattleJoin: return "BATTLE_JOIN";
    case kBattleEvent: return "BATTLE_EVENT";
    case kUseDoor: return "USE_DOOR";
    case kSendParental: return "SEND_PARENTAL";
    case kGoneFishin: return "GONE_FISHIN";
    case kSteam: return "STEAM";
    case kPetBattle: return "PET_BATTLE";
    case kNpc: return "NPC";
    case kSpecial: return "SPECIAL";
    case kSendParticleEffectV2: return "SEND_PARTICLE_EFFECT_V2";
    case kActiveArrowToItem: return "ACTIVE_ARROW_TO_ITEM";
    case kSelectTileIndex: return "SELECT_TILE_INDEX";
    case kSendPlayerTributeData: return "SEND_PLAYER_TRIBUTE_DATA";
    case kFtueSetItemToQuickInventory: return "FTUE_SET_ITEM_TO_QUICK_INVENTORY";
    case kPveNpc: return "PVE_NPC";
    case kPvpCardBattle: return "PVP_CARD_BATTLE";
    case kPveApplyPlayerDamage: return "PVE_APPLY_PLAYER_DAMAGE";
    case kPveNpcPositionUpdate: return "PVE_NPC_POSITION_UPDATE";
    case kSetExtraMods: return "SET_EXTRA_MODS";
    case kOnStepOnTileMod: return "ON_STEP_ON_TILE_MOD";
    default: break;
    }
    return "UNKNOWN";
}

[[clang::annotate("obf: mba(prob=40)")]]
PipeMap parsePipeMap(std::string_view text) {
    PipeMap out;
    size_t start = 0;
    while (start <= text.size()) {
        const size_t end = std::min(text.find('\n', start), text.size());
        const std::string_view line = text.substr(start, end - start);
        if (!line.empty()) {
            const size_t bar = line.find('|');
            if (bar != std::string_view::npos) {
                const std::string_view key = trim(line.substr(0, bar));
                if (!key.empty()) {
                    out.emplace_back(std::string(key), std::string(line.substr(bar + 1)));
                }
            }
        }
        if (end == text.size()) {
            break;
        }
        start = end + 1;
    }
    return out;
}

std::string pipeValue(const PipeMap& map, std::string_view key) {
    for (const auto& entry : map) {
        if (entry.first == key) {
            return entry.second;
        }
    }
    return {};
}

int32_t pipeInt(const PipeMap& map, std::string_view key, int32_t fallback) {
    const std::string text = pipeValue(map, key);
    if (text.empty()) {
        return fallback;
    }
    const std::string trimmed = std::string(trim(text));
    char* end = nullptr;
    const long long parsed = std::strtoll(trimmed.c_str(), &end, 10);
    if (end == trimmed.c_str()) {
        return fallback;
    }
    return static_cast<int32_t>(parsed);
}

uint32_t pipeUInt(const PipeMap& map, std::string_view key, uint32_t fallback) {
    const std::string text = pipeValue(map, key);
    if (text.empty()) {
        return fallback;
    }
    const std::string trimmed = std::string(trim(text));
    char* end = nullptr;
    const unsigned long long parsed = std::strtoull(trimmed.c_str(), &end, 10);
    if (end == trimmed.c_str()) {
        return fallback;
    }
    return static_cast<uint32_t>(parsed);
}

bool parseChatInput(std::string_view text, std::string& name, std::string& message) {
    name.clear();
    message.clear();

    constexpr std::string_view kMarker = "action|input";
    const size_t marker = text.find(kMarker);
    if (marker == std::string_view::npos) {
        return false;
    }

    constexpr std::string_view kTextKey = "|text|";
    const size_t textKey = text.find(kTextKey, marker + kMarker.size());
    if (textKey == std::string_view::npos) {
        // No `|text|` section, so there is no speaker to read and the whole
        // line is the message. GTBot-JS's LuaBridge lands in the same place.
        message = std::string(trimChat(text));
        return true;
    }

    const size_t speakerStart = textKey + kTextKey.size();
    const size_t speakerEnd = text.find_first_of("|\r\n", speakerStart);
    if (speakerEnd == std::string_view::npos) {
        message = std::string(trimChat(text));
        return true;
    }

    name = std::string(trimChat(text.substr(speakerStart, speakerEnd - speakerStart)));
    message = std::string(trimChat(text.substr(speakerEnd + 1)));
    return true;
}

// ---------------------------------------------------------------------------
// Extra data
// ---------------------------------------------------------------------------

const VariantList& GameUpdatePacket::objectData() const {
    if (!objectData_.has_value()) {
        VariantList parsed;
        if (!extraData_.empty()) {
            ByteReader reader(extraData_);
            Result<VariantList> decoded = VariantList::parse(reader);
            if (!decoded.hasError() && !reader.overflowed()) {
                parsed = std::move(decoded.value());
            }
        }
        objectData_ = std::move(parsed);
    }
    return *objectData_;
}

std::string GameUpdatePacket::functionName() const {
    const VariantList& data = objectData();
    if (data.empty()) {
        return {};
    }
    return data.at(0).asString();
}

PipeMap GameUpdatePacket::functionPayload() const {
    const VariantList& data = objectData();
    if (data.size() < 2) {
        return {};
    }
    return parsePipeMap(data.at(1).asString());
}

std::string GameUpdatePacket::describe() const {
    std::ostringstream out;
    out << "GUP(" << packetType::name(packetType_) << " type=0x" << std::hex
        << static_cast<int>(packetType_) << std::dec;
    if (innerNetId_ != 0) {
        out << ", netId=" << innerNetId_;
    }
    if (targetNetId_ != 0) {
        out << ", targetNetId=" << targetNetId_;
    }
    if (intX_ != 0 || intY_ != 0) {
        out << ", tile=(" << intX_ << ',' << intY_ << ')';
    }
    if (value_ != 0) {
        out << ", value=" << value_;
    }
    out << ", extra=" << extraData_.size() << 'B';
    if (packetType_ == packetType::kCallFunction) {
        const std::string function = functionName();
        if (!function.empty()) {
            out << ", fn=" << function;
        }
    }
    out << ')';
    return out.str();
}

// ---------------------------------------------------------------------------
// Builders
// ---------------------------------------------------------------------------

GameUpdatePacket GameUpdatePacket::tileChangeRequest(float playerX, float playerY, int32_t tileX,
                                                     int32_t tileY, int32_t itemId,
                                                     bool facingLeft) {
    GameUpdatePacket packet;
    packet.setPacketType(packetType::kTileChangeRequest);
    packet.setVectorX(playerX);
    packet.setVectorY(playerY);
    packet.setIntX(tileX);
    packet.setIntY(tileY);
    packet.setValue(static_cast<uint32_t>(itemId < 0 ? 0 : itemId));
    // No PUNCH/PLACE/STANDING here: those live on the State packet that
    // follows (GrowNest leaves them at default too). The facing bit is the one
    // flag the retail client does set on this packet (0x10 when facing left,
    // observed on every placement in both live captures), so it is set here
    // rather than left clear.
    packet.setFlags(facingLeft ? updateFlags::kFacingLeft : updateFlags::kNone);
    return packet;
}

GameUpdatePacket GameUpdatePacket::tileActionState(float playerX, float playerY, int32_t tileX,
                                                   int32_t tileY, int32_t itemId, bool punch,
                                                   bool facingLeft) {
    GameUpdatePacket packet;
    packet.setPacketType(packetType::kState);
    packet.setVectorX(playerX);
    packet.setVectorY(playerY);
    packet.setIntX(tileX);
    packet.setIntY(tileY);
    // Live capture 2026-10-18: the State packet carries the item id when
    // placing (val=2 for dirt) and 0 when punching, and always has kTileChange
    // set -- the flags are 0xC20 for a place and 0xA20 for a punch.
    packet.setValue(punch ? 0u : static_cast<uint32_t>(itemId < 0 ? 0 : itemId));
    uint32_t flags = updateFlags::kTileChange | (punch ? updateFlags::kPunch : updateFlags::kPlace) |
                     updateFlags::kStanding;
    if (facingLeft) {
        flags |= updateFlags::kFacingLeft;
    }
    packet.setFlags(flags);
    return packet;
}

std::vector<GameUpdatePacket> GameUpdatePacket::tileAction(float playerX, float playerY,
                                                         int32_t tileX, int32_t tileY,
                                                         int32_t itemId, bool punch) {
    std::vector<GameUpdatePacket> packets;
    packets.reserve(3);
    // The facing is derived by comparing the target tile against the player's
    // own tile, which is why this needs both and not just the world position.
    // All three packets carry the same facing so the trio never claims two
    // directions at once.
    const int32_t baseX = static_cast<int32_t>(std::floor(playerX / 32.0f));
    const bool facingLeft = baseX > tileX;
    packets.push_back(tileChangeRequest(playerX, playerY, tileX, tileY, itemId, facingLeft));
    packets.push_back(tileActionState(playerX, playerY, tileX, tileY, itemId, punch, facingLeft));
    if (!punch) {
        // The retail 5.61 client (trace-20261030-145534, this server era) closes
        // every *placement* with a third packet: a bare standing State with
        // val=0 and ix=iy=-1, flags 0x20 facing right / 0x30 facing left. The
        // punch carries no such packet -- a two-packet punch is accepted (live
        // 2026-11-05: break works) while the two-packet place is ignored by the
        // server (live 2026-11-05c: break works, place does not). The reset is
        // what finishes the placement.
        GameUpdatePacket reset;
        reset.setPacketType(packetType::kState);
        reset.setVectorX(playerX);
        reset.setVectorY(playerY);
        reset.setIntX(-1);
        reset.setIntY(-1);
        reset.setValue(0);
        reset.setFlags(updateFlags::kStanding |
                       (facingLeft ? updateFlags::kFacingLeft : updateFlags::kNone));
        packets.push_back(reset);
    }
    return packets;
}

std::vector<GameUpdatePacket> GameUpdatePacket::fishAction(float playerX, float playerY,
                                                           int32_t tileX, int32_t tileY,
                                                           int32_t baitItemId, bool reel) {
    // Cast and reel both use the same 3-packet place sequence (gtools click_packet):
    //   1. TileChangeRequest (value=bait, int_x/y=tile)
    //   2. State kTileChange|kPlace|kStanding (value=bait, int_x/y=tile)
    //   3. State kStanding (value=0, int_x=int_y=-1)  -- reset
    // Reel adds a 4th packet: another State kStanding (value=0, int_x=int_y=-1)
    // that the server uses to remove the bobber (gtools send_reel_packet extra).
    std::vector<GameUpdatePacket> packets = tileAction(playerX, playerY, tileX, tileY, baitItemId, false);
    if (reel) {
        const int32_t baseX = static_cast<int32_t>(std::floor(playerX / 32.0f));
        const bool facingLeft = baseX > tileX;
        GameUpdatePacket extra;
        extra.setPacketType(packetType::kState);
        extra.setVectorX(playerX);
        extra.setVectorY(playerY);
        extra.setIntX(-1);
        extra.setIntY(-1);
        extra.setValue(0);
        extra.setFlags(updateFlags::kStanding | (facingLeft ? updateFlags::kFacingLeft : updateFlags::kNone));
        packets.push_back(extra);
    }
    return packets;
}

GameUpdatePacket GameUpdatePacket::objectActivate(float objectX, float objectY,
                                                uint32_t objectUid) {
    GameUpdatePacket packet;
    packet.setPacketType(packetType::kItemActivateObjectRequest);
    packet.setVectorX(objectX);
    packet.setVectorY(objectY);
    packet.setValue(objectUid);
    // Mori and GrowNest carry the uid in `value`, which is what we keep; the
    // live 2026-10-18 capture shows the real client puts it in int_x instead
    // and a small sequence number in `value`. Set both so either reading is
    // satisfied -- the server honours the collect either way.
    packet.setIntX(static_cast<int32_t>(objectUid));
    return packet;
}

GameUpdatePacket GameUpdatePacket::tileActivate(float playerX, float playerY, int32_t tileX,
                                               int32_t tileY) {
    GameUpdatePacket packet;
    packet.setPacketType(packetType::kTileActivateRequest);
    packet.setVectorX(playerX);
    packet.setVectorY(playerY);
    packet.setIntX(tileX);
    packet.setIntY(tileY);
    return packet;
}

GameUpdatePacket GameUpdatePacket::itemActivate(int32_t itemId) {
    GameUpdatePacket packet;
    packet.setPacketType(packetType::kItemActivateRequest);
    packet.setValue(static_cast<uint32_t>(itemId < 0 ? 0 : itemId));
    return packet;
}

GameUpdatePacket GameUpdatePacket::consoleMessage(std::string_view message, int32_t actorNetId) {
    std::string text = "action|say\n";
    text += "msg|";
    text += message;
    text += '\n';

    VariantList data;
    data.push_back(Variant(std::move(text)));
    return callFunction("OnConsoleMessage", std::move(data));
}

GameUpdatePacket GameUpdatePacket::playerUpdate(int32_t actorNetId, float x, float y,
                                               int32_t movingFrame) {
    GameUpdatePacket packet;
    packet.setPacketType(packetType::kState);
    // A walk is the client's State packet with the walk AND standing bits set,
    // a -1 tile (no tile interaction) and the target in world pixels. Mori sends
    // exactly this (core.rs::walk); the server ignores a State packet that lacks
    // the standing bit, which is why a plain "sync" flag never moved the bot.
    // `movingFrame` is reused as the facing hint: negative means facing left, so
    // the caller does not need a second parameter for a two-state value.
    packet.setInnerNetId(actorNetId);
    packet.setVectorX(x);
    packet.setVectorY(y);
    packet.setIntX(-1);
    packet.setIntY(-1);
    packet.setValue(0);
    uint32_t flags = updateFlags::kWalk | updateFlags::kStanding;
    if (movingFrame < 0) {
        flags |= updateFlags::kFacingLeft;
    }
    packet.setFlags(flags);
    return packet;
}

GameUpdatePacket GameUpdatePacket::pingReply(uint32_t challenge, uint32_t stamp,
                                            float buildRangePixels, float punchRangePixels) {
    // Capture 20261030-145534: challenge 223 -> 0xAAAB791D, 477 ->
    // 0xAAAB81C1. Unlike the login hash, this excludes the NUL terminator.
    uint32_t hash = 0x55555555u;
    for (const char digit : std::to_string(challenge)) {
        hash = ((hash << 5) | (hash >> 27)) + static_cast<uint8_t>(digit);
    }
    GameUpdatePacket packet;
    packet.setPacketType(packetType::kPingReply);
    packet.setTargetNetId(static_cast<int32_t>(hash));
    packet.setValue(stamp);
    packet.setVectorX(buildRangePixels);
    packet.setVectorY(punchRangePixels);
    packet.setFlags(updateFlags::kNone);
    return packet;
}

GameUpdatePacket GameUpdatePacket::callFunction(std::string_view function, VariantList arguments) {
    GameUpdatePacket packet;
    packet.setPacketType(packetType::kCallFunction);
    packet.setFlags(updateFlags::kSync | updateFlags::kExtended);
    if (arguments.empty() || arguments.at(0).asString() != function) {
        arguments.insert(0, Variant(std::string(function)));
    }
    packet.setExtraData(encodeVariantList(arguments));
    return packet;
}

// ---------------------------------------------------------------------------
// Codec
// ---------------------------------------------------------------------------

void GameUpdatePacket::serialize(ByteWriter& writer) const {
    writer.writeU8(packetType_);
    writer.writeU8(objectType_);
    writer.writeU8(jumpCount_);
    writer.writeU8(animationType_);
    writer.writeI32(innerNetId_);
    writer.writeI32(targetNetId_);
    writer.writeU32(flags_);
    writer.writeF32(floatVariable_);
    writer.writeU32(value_);
    writer.writeF32(vectorX_);
    writer.writeF32(vectorY_);
    writer.writeF32(vectorX2_);
    writer.writeF32(vectorY2_);
    writer.writeF32(particleRotation_);
    writer.writeI32(intX_);
    writer.writeI32(intY_);
    writer.writeU32(static_cast<uint32_t>(extraData_.size()));
    writer.writeBytes(extraData_);
}

GamePacket GameUpdatePacket::toPacket() const {
    ByteWriter writer;
    serialize(writer);
    // All observed client GameUpdatePackets without extended data in the retail
    // 2026-10-30 capture have a 57-byte payload: the 56-byte header and one
    // trailing zero. The declared extraDataSize remains zero. Keep that wire
    // shape for empty updates; real extended data already follows the header.
    if (extraData_.empty() && (flags_ & updateFlags::kExtended) == 0) {
        writer.writeU8(0);
    }
    return GamePacket(netid::GameUpdatePacket, writer.take());
}

Result<GameUpdatePacket> GameUpdatePacket::fromPacket(const GamePacket& packet) {
    if (packet.netId() != netid::GameUpdatePacket) {
        return Error(core::ErrorCode::PACKET_PARSE_ERROR, "packet is not a GameUpdatePacket")
            .with("netId", std::to_string(packet.netId()));
    }
    return parse(packet.payload());
}

Result<GameUpdatePacket> GameUpdatePacket::parse(std::span<const uint8_t> payload) {
    if (payload.size() < kHeaderSize) {
        return Error(core::ErrorCode::PACKET_TRUNCATED, "GameUpdatePacket header is truncated")
            .with("size", std::to_string(payload.size()));
    }
    ByteReader reader(payload);
    GameUpdatePacket packet;
    packet.packetType_ = reader.readU8();
    packet.objectType_ = reader.readU8();
    packet.jumpCount_ = reader.readU8();
    packet.animationType_ = reader.readU8();
    packet.innerNetId_ = reader.readI32();
    packet.targetNetId_ = reader.readI32();
    packet.flags_ = reader.readU32();
    packet.floatVariable_ = reader.readF32();
    packet.value_ = reader.readU32();
    packet.vectorX_ = reader.readF32();
    packet.vectorY_ = reader.readF32();
    packet.vectorX2_ = reader.readF32();
    packet.vectorY2_ = reader.readF32();
    packet.particleRotation_ = reader.readF32();
    packet.intX_ = reader.readI32();
    packet.intY_ = reader.readI32();
    const uint32_t declaredExtraSize = reader.readU32();
    // Inventory deltas are a fixed header when the extended bit is clear.
    const bool inventoryDelta = packet.packetType_ == packetType::kModifyItemInventory &&
                                (packet.flags_ & updateFlags::kExtended) == 0;
    const uint32_t extraSize = inventoryDelta ? 0 : declaredExtraSize;
    if (reader.overflowed()) {
        return Error(core::ErrorCode::PACKET_TRUNCATED, "GameUpdatePacket header is truncated");
    }
    if (extraSize > reader.remaining()) {
        return Error(core::ErrorCode::PACKET_TRUNCATED, "GameUpdatePacket extra data is truncated")
            .with("declared", std::to_string(extraSize))
            .with("available", std::to_string(reader.remaining()));
    }
    const auto extra = reader.readBytes(extraSize);
    packet.extraData_.assign(extra.begin(), extra.end());
    return packet;
}

} // namespace zephyr::protocol
