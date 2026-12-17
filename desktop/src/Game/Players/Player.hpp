#pragma once

// Player state, both the bot's own character and the characters in its world.

#include <array>
#include <cmath>
#include <cstdint>
#include <mutex>
#include <optional>
#include <string_view>
#include <string>
#include <unordered_map>
#include <vector>

#include "Core/Error.hpp"
#include "Game/Items/ClothingSlot.hpp"

namespace zephyr::game {

using core::Error;
using core::ErrorCode;
using core::Status;

enum class PlayerState : uint8_t {
    Idle = 0,
    Walking = 1,
    Punching = 2,
    Placing = 3,
    Swimming = 4,
    Climbing = 5,
    Sliding = 6,
    Jumping = 7,
};

const char* toString(PlayerState state) noexcept;

/// Standing positions use row * 32 + 2 on the wire; the floor is 30 pixels lower.
inline constexpr float kPlayerFeetOffsetPixels = 30.0f;

/// The retail client's world-position-to-tile conversion:
/// `tile = floor((x + 10) / 32), floor((y + 15) / 32)`. The offsets are the
/// avatar sprite's centring within the cell; without them a readout, a path
/// step and an automation target all sit one tile off from the game's own
/// (gtproxy docs/07-tuzaklar.md, verified against a real log: 1093,738 ->
/// 34,23). Every pixel->tile conversion of a *player* goes through these.
inline constexpr float kPlayerTileOffsetX = 10.0f;
inline constexpr float kPlayerTileOffsetY = 15.0f;

[[nodiscard]] inline int32_t playerTileX(float worldX) noexcept {
    return static_cast<int32_t>(std::floor((worldX + kPlayerTileOffsetX) / 32.0f));
}
[[nodiscard]] inline int32_t playerTileY(float worldY) noexcept {
    return static_cast<int32_t>(std::floor((worldY + kPlayerTileOffsetY) / 32.0f));
}

struct Player {
    int32_t netId = 0;
    int32_t userId = 0;
    std::string name;
    std::string country;
    /// Position in whole tiles; the wire carries world pixels.
    int32_t x = 0;
    int32_t y = 0;
    /// The position the server last reported, in world pixels, which is what
    /// the reach check on a punch or a place is measured against. `x`/`y` are
    /// this divided by 32 and floored. Zero until the server sends a State
    /// packet, so callers must fall back to `x * 32.0f` rather than trust it.
    float worldX = 0.0f;
    float worldY = 0.0f;
    int32_t direction = 0;       ///< 0 right, 1 left
    int32_t movingFrame = 0;
    PlayerState state = PlayerState::Idle;
    bool isLocal = false;
    bool invisible = false;
    uint32_t modState = 0;
    uint32_t superModState = 0;
    std::string collisionRect;
    std::string titleIcon;

    /// Worn item ids per clothing slot; 0 means empty.
    std::array<uint32_t, clothingSlot::kCount> clothing{};
    /// Skin and hair colours, packed as items.dat packs colours (blue first).
    uint32_t skinColor = 0xFFFFFFFF;
    uint32_t hairColor = 0xFFFFFFFF;
    /// The avatar payload exactly as the server sent it.
    std::string rawAvatar;

    // Equipment slots (inventory index -> item id).
    std::array<uint16_t, 7> equipment{};

    /// True when this player is a moderator or a super-moderator, or is
    /// invisible. The three flags are what Mori's `OnSpawn` checks
    /// (`core.rs:1410`): `mstate`/`smstate` are the moderation tiers the server
    /// assigns, and `invis` is how a moderator hides in a world. Any one of them
    /// means a human who can ban the account is present.
    [[nodiscard]] bool isModerator() const noexcept {
        return modState > 0 || superModState > 0 || invisible;
    }

    [[nodiscard]] uint64_t positionKey() const noexcept {
        return (static_cast<uint64_t>(static_cast<uint32_t>(x)) << 32) |
               static_cast<uint32_t>(y);
    }
    [[nodiscard]] std::string describe() const;
};

/// Owns every player visible to one bot. All accessors are internally locked
/// because packets arrive on the network thread while the UI reads snapshots.
class PlayerManager {
public:
    struct RosterEntry {
        int32_t netId;
        int32_t userId;
        std::string name;
        int32_t x;
        int32_t y;
        PlayerState state;
        bool isLocal;
    };

    PlayerManager() = default;

    void setLocalPlayer(int32_t netId);
    void add(const Player& player);
    void remove(int32_t netId);
    void clear();

    [[nodiscard]] bool updatePosition(int32_t netId, int32_t x, int32_t y, int32_t direction,
                                      int32_t movingFrame, PlayerState state);
    /// Same, but from the position the server actually sent: world pixels.
    [[nodiscard]] bool updatePosition(int32_t netId, float worldX, float worldY, int32_t direction,
                                      int32_t movingFrame, PlayerState state);
    void updateAppearance(int32_t netId, const std::array<uint32_t, clothingSlot::kCount>& ids,
                          std::optional<uint32_t> skinColor = {});
    [[nodiscard]] std::optional<std::array<uint32_t, clothingSlot::kCount>> clothingSnapshot(int32_t netId) const;
    void updateEquipment(int32_t netId, size_t slot, uint16_t itemId);

    [[nodiscard]] const Player* find(int32_t netId) const;
    [[nodiscard]] Player* find(int32_t netId);
    [[nodiscard]] const Player* find(std::string_view name) const;
    [[nodiscard]] const Player* local() const;
    /// Owned copies for consumers that allocate/call out after releasing the player lock.
    [[nodiscard]] std::optional<Player> playerSnapshot(int32_t netId) const;
    [[nodiscard]] std::optional<Player> playerSnapshot(std::string_view name) const;
    [[nodiscard]] std::vector<Player> playerSnapshots() const;
    [[nodiscard]] int32_t localNetId() const;
    struct FollowTiles {
        int32_t localX, localY, ownerX, ownerY;
    };
    [[nodiscard]] std::optional<FollowTiles> followTiles(std::string_view growId) const;

    /// Players whose tile equals the argument.
    [[nodiscard]] std::vector<int32_t> playersAt(int32_t x, int32_t y) const;
    [[nodiscard]] std::vector<const Player*> snapshot() const;
    [[nodiscard]] std::vector<RosterEntry> rosterSnapshot() const;
    [[nodiscard]] size_t size() const;

private:
    mutable std::mutex mutex_;
    std::unordered_map<int32_t, Player> players_;
    int32_t localNetId_ = 0;
};

} // namespace zephyr::game
