#pragma once

// GameUpdatePacket: the envelope that carries almost every gameplay event.
//
// A packet with outer net id 5 (netid::GameUpdatePacket) carries a fixed
// 56 byte binary header followed by an `extra_data` block. `packet_type`
// selects the meaning of both the header fields and the block: for most types
// the block is a serialised variant list, but SendMapData puts the raw world
// blob there instead.
//
//   offset size field
//   0      1    packet_type
//   1      1    object_type
//   2      1    jump_count        (tile X, or the npc index)
//   3      1    animation_type    (action id, or the npc action)
//   4      4    net_id            int32
//   8      4    target_net_id     int32
//   12     4    flags             uint32, see updateFlags
//   16     4    float_variable
//   20     4    value             uint32
//   24     4    vector_x          float, world pixels
//   28     4    vector_y          float, world pixels
//   32     4    vector_x2         float
//   36     4    vector_y2         float
//   40     4    particle_rotation float
//   44     4    int_x             int32
//   48     4    int_y             int32
//   52     4    extra_data_size   uint32
//   56     ...  extra_data
//
// All integers are little endian. The table below was cross checked against
// two independent implementations of the protocol (arvcx/GTBot-JS and the
// GrowNest Rust engine) and against real captured traffic.

#include <cstdint>
#include <optional>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "Core/Error.hpp"
#include "Protocol/GamePacket.hpp"
#include "Protocol/VariantList.hpp"

namespace zephyr::protocol {

/// Inner `packet_type` values of a GameUpdatePacket.
namespace packetType {
inline constexpr uint8_t kState = 0x00;
inline constexpr uint8_t kCallFunction = 0x01;
inline constexpr uint8_t kUpdateStatus = 0x02;
inline constexpr uint8_t kTileChangeRequest = 0x03;
inline constexpr uint8_t kMapData = 0x04;
inline constexpr uint8_t kTileUpdate = 0x05;
inline constexpr uint8_t kTileUpdateMultiple = 0x06;
inline constexpr uint8_t kTileActivateRequest = 0x07;
inline constexpr uint8_t kTileApplyDamage = 0x08;
inline constexpr uint8_t kSendInventoryState = 0x09;
inline constexpr uint8_t kItemActivateRequest = 0x0A;
inline constexpr uint8_t kItemActivateObjectRequest = 0x0B;
inline constexpr uint8_t kTileTreeState = 0x0C;
inline constexpr uint8_t kModifyItemInventory = 0x0D;
inline constexpr uint8_t kItemChangeObject = 0x0E;
inline constexpr uint8_t kSendLock = 0x0F;
inline constexpr uint8_t kSendItemDatabaseData = 0x10;
inline constexpr uint8_t kSendParticleEffect = 0x11;
inline constexpr uint8_t kSetIconState = 0x12;
inline constexpr uint8_t kItemEffect = 0x13;
inline constexpr uint8_t kSetCharacterState = 0x14;
inline constexpr uint8_t kPingReply = 0x15;
inline constexpr uint8_t kPingRequest = 0x16;
inline constexpr uint8_t kGotPunched = 0x17;
inline constexpr uint8_t kAppCheckResponse = 0x18;
inline constexpr uint8_t kAppIntegrityFail = 0x19;
inline constexpr uint8_t kDisconnect = 0x1A;
inline constexpr uint8_t kBattleJoin = 0x1B;
inline constexpr uint8_t kBattleEvent = 0x1C;
inline constexpr uint8_t kUseDoor = 0x1D;
inline constexpr uint8_t kSendParental = 0x1E;
inline constexpr uint8_t kGoneFishin = 0x1F;
inline constexpr uint8_t kSteam = 0x20;
inline constexpr uint8_t kPetBattle = 0x21;
inline constexpr uint8_t kNpc = 0x22;
inline constexpr uint8_t kSpecial = 0x23;
inline constexpr uint8_t kSendParticleEffectV2 = 0x24;
inline constexpr uint8_t kActiveArrowToItem = 0x25;
inline constexpr uint8_t kSelectTileIndex = 0x26;
inline constexpr uint8_t kSendPlayerTributeData = 0x27;
inline constexpr uint8_t kFtueSetItemToQuickInventory = 0x28;
inline constexpr uint8_t kPveNpc = 0x29;
inline constexpr uint8_t kPvpCardBattle = 0x2A;
inline constexpr uint8_t kPveApplyPlayerDamage = 0x2B;
inline constexpr uint8_t kPveNpcPositionUpdate = 0x2C;
inline constexpr uint8_t kSetExtraMods = 0x2D;
inline constexpr uint8_t kOnStepOnTileMod = 0x2E;

[[nodiscard]] const char* name(uint8_t value) noexcept;
} // namespace packetType

/// Bit flags stored in the header `flags` field.
namespace updateFlags {
inline constexpr uint32_t kNone = 0x00000000;
inline constexpr uint32_t kWalk = 0x00000001;
inline constexpr uint32_t kFacingLeft = 0x00000010;
inline constexpr uint32_t kStanding = 0x00000020;
inline constexpr uint32_t kExtended = 0x00000008;
inline constexpr uint32_t kPunch = 0x00000200;
inline constexpr uint32_t kPlace = 0x00000400;
inline constexpr uint32_t kTileChange = 0x00000800;
/// The old name for kWalk. A walk is the one bit that is set by default.
inline constexpr uint32_t kSync = kWalk;
} // namespace updateFlags

/// `actionId` carried by a TileChangeRequest, and the item id in `value` that
/// stands for the fist. Live capture 2026-10-18: a punch echoes with
/// value == 18, not 0.
namespace actionId {
inline constexpr uint8_t kPunch = 0;
inline constexpr uint8_t kPlace = 1;
inline constexpr uint8_t kWalk = 3;
inline constexpr uint8_t kPunchHit = 5;

/// The fist's item id, the `value` a punch carries.
inline constexpr uint32_t kFistItemId = 18;
inline constexpr uint16_t kWrenchItemId = 32;
} // namespace actionId

/// `animation_type` of an Npc packet.
namespace npcAction {
inline constexpr uint8_t kFullState = 0;
inline constexpr uint8_t kDelete = 1;
inline constexpr uint8_t kAdd = 2;
inline constexpr uint8_t kMoveTo = 3;
inline constexpr uint8_t kSucked = 4;
inline constexpr uint8_t kBurp = 5;
inline constexpr uint8_t kTeleport = 6;
inline constexpr uint8_t kDie = 7;
inline constexpr uint8_t kPunch = 8;
inline constexpr uint8_t kOuch = 9;
inline constexpr uint8_t kAttack = 10;
inline constexpr uint8_t kPrepareToAttack = 11;
} // namespace npcAction

/// One `key|value` line of the server's pipe map payloads.
using PipeMap = std::vector<std::pair<std::string, std::string>>;

/// Splits a server pipe map ("a|1\nb|2") into key/value pairs. Keys are
/// trimmed, values are kept verbatim because several of them are themselves
/// nested pipe maps.
PipeMap parsePipeMap(std::string_view text);
/// Value of `key` inside a pipe map, or an empty string.
std::string pipeValue(const PipeMap& map, std::string_view key);
/// Parses `text` as a signed integer, returning `fallback` when it is not one.
int32_t pipeInt(const PipeMap& map, std::string_view key, int32_t fallback = 0);
/// Parses `text` as an unsigned integer, returning `fallback` when it is not one.
uint32_t pipeUInt(const PipeMap& map, std::string_view key, uint32_t fallback = 0);

/// True when a console message is really a player chat line.
///
/// Chat arrives inside `OnConsoleMessage`, wrapped as
/// `action|input\n|text|<name>|<message>` — the shape the game itself sends when
/// a player types, with the speaker added by the server. An `action|input` line
/// with no `|text|` section still counts, with the whole line as the message and
/// no speaker; a plain console line is not chat at all.
bool parseChatInput(std::string_view text, std::string& name, std::string& message);

class GameUpdatePacket {
public:
    GameUpdatePacket() = default;

    // -- Header ---------------------------------------------------------------
    [[nodiscard]] uint8_t packetType() const noexcept { return packetType_; }
    [[nodiscard]] uint8_t objectType() const noexcept { return objectType_; }
    [[nodiscard]] uint8_t jumpCount() const noexcept { return jumpCount_; }
    [[nodiscard]] uint8_t animationType() const noexcept { return animationType_; }
    [[nodiscard]] int32_t innerNetId() const noexcept { return innerNetId_; }
    [[nodiscard]] int32_t targetNetId() const noexcept { return targetNetId_; }
    [[nodiscard]] uint32_t flags() const noexcept { return flags_; }
    [[nodiscard]] float floatVariable() const noexcept { return floatVariable_; }
    [[nodiscard]] uint32_t value() const noexcept { return value_; }
    [[nodiscard]] float vectorX() const noexcept { return vectorX_; }
    [[nodiscard]] float vectorY() const noexcept { return vectorY_; }
    [[nodiscard]] float vectorX2() const noexcept { return vectorX2_; }
    [[nodiscard]] float vectorY2() const noexcept { return vectorY2_; }
    [[nodiscard]] float particleRotation() const noexcept { return particleRotation_; }
    [[nodiscard]] int32_t intX() const noexcept { return intX_; }
    [[nodiscard]] int32_t intY() const noexcept { return intY_; }

    [[nodiscard]] bool has(uint32_t flag) const noexcept { return (flags_ & flag) != 0; }

    /// Net id of the actor this update applies to.
    [[nodiscard]] int32_t actorNetId() const noexcept { return innerNetId_; }

    void setPacketType(uint8_t value) noexcept { packetType_ = value; }
    void setObjectType(uint8_t value) noexcept { objectType_ = value; }
    void setJumpCount(uint8_t value) noexcept { jumpCount_ = value; }
    void setAnimationType(uint8_t value) noexcept { animationType_ = value; }
    void setInnerNetId(int32_t value) noexcept { innerNetId_ = value; }
    void setTargetNetId(int32_t value) noexcept { targetNetId_ = value; }
    void setFlags(uint32_t value) noexcept { flags_ = value; }
    void setFloatVariable(float value) noexcept { floatVariable_ = value; }
    void setValue(uint32_t value) noexcept { value_ = value; }
    void setVectorX(float value) noexcept { vectorX_ = value; }
    void setVectorY(float value) noexcept { vectorY_ = value; }
    void setVectorX2(float value) noexcept { vectorX2_ = value; }
    void setVectorY2(float value) noexcept { vectorY2_ = value; }
    void setParticleRotation(float value) noexcept { particleRotation_ = value; }
    void setIntX(int32_t value) noexcept { intX_ = value; }
    void setIntY(int32_t value) noexcept { intY_ = value; }

    // -- Extra data -----------------------------------------------------------
    /// Raw `extra_data` block, still in whatever form the type dictates.
    [[nodiscard]] const std::vector<uint8_t>& extraData() const noexcept { return extraData_; }
    void setExtraData(std::vector<uint8_t> value) {
        extraData_ = std::move(value);
        objectData_.reset();
    }

    /// `extra_data` decoded as a variant list. Empty for types that use the
    /// block for something else (SendMapData) and for a malformed block.
    [[nodiscard]] const VariantList& objectData() const;

    /// Name of a CallFunction (`object_data[0]`), or an empty string.
    [[nodiscard]] std::string functionName() const;
    /// Pipe map carried by a CallFunction, already parsed.
    [[nodiscard]] PipeMap functionPayload() const;

    /// Pixel position divided down to whole tiles.
    [[nodiscard]] int32_t tileX() const noexcept { return static_cast<int32_t>(vectorX_ / 32.0f); }
    [[nodiscard]] int32_t tileY() const noexcept { return static_cast<int32_t>(vectorY_ / 32.0f); }

    [[nodiscard]] std::string describe() const;

    // -- Builders -------------------------------------------------------------
    /// Step one of a tile action: the TileChangeRequest itself. `playerX/Y` is
    /// the actor's position in **world pixels**, `tileX/Y` is the target tile.
    /// `itemId` is the block being placed, or 18 (the fist's item id in the
    /// current items.dat, verified live 2026-10-18) when punching. The flags on
    /// this packet carry only the facing bit, matching the retail client: the
    /// live captures show `0x10` there whenever the player faces left (every
    /// placement in both captures, and the leftward punches), and `0x0` facing
    /// right. Sending `0x0` while the State packet claims left-facing was the
    /// one hard-coded lie in the trio.
    static GameUpdatePacket tileChangeRequest(float playerX, float playerY, int32_t tileX,
                                              int32_t tileY, int32_t itemId,
                                              bool facingLeft = false);
    /// Step two of a tile action: the State packet that actually performs the
    /// swing or the placement. It carries the kTileChange|kPunch/kPlace|kStanding
    /// flags (live capture 2026-10-18: PLACE state = 0xC20, PUNCH state = 0xA20)
    /// and `value` = the item id when placing, 0 when punching. The
    /// TileChangeRequest above carries none of that, so sending only the first
    /// packet silently does nothing on the server.
    static GameUpdatePacket tileActionState(float playerX, float playerY, int32_t tileX,
                                            int32_t tileY, int32_t itemId, bool punch,
                                            bool facingLeft);
    /// Both halves of a tile action, in the order they must be sent.
    /// `playerX/Y` in world pixels, `tileX/Y` absolute tile coordinates.
    static std::vector<GameUpdatePacket> tileAction(float playerX, float playerY, int32_t tileX,
                                                    int32_t tileY, int32_t itemId, bool punch);
    /// Fishing cast or reel packet sequence. Cast = 3 packets (same as place).
    /// Reel = 4 packets: same 3 + an extra STANDING State with ix=iy=-1 that
    /// signals the server to remove the bobber (gtools auto_fish.py send_reel_packet).
    static std::vector<GameUpdatePacket> fishAction(float playerX, float playerY, int32_t tileX,
                                                    int32_t tileY, int32_t baitItemId, bool reel);
    /// The **client's own** console line (`CallFunction OnConsoleMessage`). Not
    /// chat: a chat line is a text action, `action|input\n|text|<line>\n`, sent
    /// through `BotConnection::sendText` (see `Bot::say`). This builder was named
    /// `say` and wired to chat, which is why nothing a bot said ever appeared —
    /// the server has no handler for the client's console.
    static GameUpdatePacket consoleMessage(std::string_view message, int32_t actorNetId = 0);
    /// Position update for the local player, in world pixels.
    static GameUpdatePacket playerUpdate(int32_t actorNetId, float x, float y, int32_t movingFrame);
    /// Reply to the server challenge; ranges are pixels, not player coordinates.
    /// `stamp` is our own elapsed millisecond counter.
    static GameUpdatePacket pingReply(uint32_t challenge, uint32_t stamp,
                                      float buildRangePixels, float punchRangePixels);
    /// Equip / unequip an item. This is a packet, not a text action: the game
    /// reads it as an ItemActivateRequest, so there is no `action|equip` verb.
    static GameUpdatePacket itemActivate(int32_t itemId);
    /// ItemActivateObjectRequest: picks a dropped item up. `objectUid` is the
    /// dropped item's uid and `objectX/Y` its **world pixel** position, which is
    /// the object's own position, not the player's (Mori core.rs::collect).
    static GameUpdatePacket objectActivate(float objectX, float objectY, uint32_t objectUid);
    /// TileActivateRequest: activates the tile at absolute (tileX, tileY). The
    /// player's own world-pixel position rides in vector_x/y (Mori
    /// core.rs::active_tile).
    static GameUpdatePacket tileActivate(float playerX, float playerY, int32_t tileX,
                                         int32_t tileY);
    /// Raw CallFunction, used by the scripting layer.
    static GameUpdatePacket callFunction(std::string_view function, VariantList arguments);

    // -- Codec ----------------------------------------------------------------
    /// Wraps the update in a full GamePacket frame.
    [[nodiscard]] GamePacket toPacket() const;

    /// Decodes a GamePacket whose net id is GAME_UPDATE_PACKET.
    static Result<GameUpdatePacket> fromPacket(const GamePacket& packet);

    /// Decodes the 56 byte header plus extra data block.
    static Result<GameUpdatePacket> parse(std::span<const uint8_t> payload);

    /// Writes the 56 byte header plus extra data block.
    void serialize(ByteWriter& writer) const;

private:
    uint8_t packetType_ = 0;
    uint8_t objectType_ = 0;
    uint8_t jumpCount_ = 0;
    uint8_t animationType_ = 0;
    int32_t innerNetId_ = 0;
    int32_t targetNetId_ = 0;
    uint32_t flags_ = updateFlags::kSync | updateFlags::kExtended;
    float floatVariable_ = 0.0f;
    uint32_t value_ = 0;
    float vectorX_ = 0.0f;
    float vectorY_ = 0.0f;
    float vectorX2_ = 0.0f;
    float vectorY2_ = 0.0f;
    float particleRotation_ = 0.0f;
    int32_t intX_ = 0;
    int32_t intY_ = 0;
    std::vector<uint8_t> extraData_;
    /// Lazily decoded view of extraData_; never mutated behind the object's back.
    mutable std::optional<VariantList> objectData_;
};

} // namespace zephyr::protocol
