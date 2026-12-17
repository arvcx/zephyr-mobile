#include "Game/Players/Player.hpp"

#include <cmath>
#include <cctype>

#include "Game/Text/ColorCodes.hpp"
#include <algorithm>

namespace zephyr::game {

const char* toString(PlayerState state) noexcept {
    switch (state) {
    case PlayerState::Idle: return "idle";
    case PlayerState::Walking: return "walking";
    case PlayerState::Punching: return "punching";
    case PlayerState::Placing: return "placing";
    case PlayerState::Swimming: return "swimming";
    case PlayerState::Climbing: return "climbing";
    case PlayerState::Sliding: return "sliding";
    case PlayerState::Jumping: return "jumping";
    }
    return "idle";
}

std::string Player::describe() const {
    std::string text = name.empty() ? ("player#" + std::to_string(netId)) : name;
    text += " @ ";
    text += std::to_string(x);
    text += ',';
    text += std::to_string(y);
    text += ' ';
    text += toString(state);
    return text;
}

void PlayerManager::setLocalPlayer(int32_t netId) {
    std::lock_guard lock(mutex_);
    localNetId_ = netId;
    Player& player = players_[netId];
    player.netId = netId;
    player.isLocal = true;
}

void PlayerManager::add(const Player& player) {
    std::lock_guard lock(mutex_);
    const auto it = players_.find(player.netId);
    if (it != players_.end()) {
        it->second = player;
        it->second.isLocal = it->first == localNetId_;
        return;
    }
    players_.emplace(player.netId, player);
}

void PlayerManager::remove(int32_t netId) {
    std::lock_guard lock(mutex_);
    if (netId == localNetId_) {
        localNetId_ = 0;
    }
    players_.erase(netId);
}

void PlayerManager::clear() {
    std::lock_guard lock(mutex_);
    players_.clear();
    localNetId_ = 0;
}

bool PlayerManager::updatePosition(int32_t netId, int32_t x, int32_t y, int32_t direction,
                                   int32_t movingFrame, PlayerState state) {
    return updatePosition(netId, static_cast<float>(x) * 32.0f, static_cast<float>(y) * 32.0f,
                          direction, movingFrame, state);
}

// The sprite anchor is not the tile origin: see playerTileX/Y in Player.hpp for
// the retail client's conversion (gtproxy docs/07-tuzaklar.md, verified
// against a real log: 1093,738 -> 34,23). The +10/+15 sprite offsets are what
// keep every tile readout and automation target on the game's own tile.
bool PlayerManager::updatePosition(int32_t netId, float worldX, float worldY, int32_t direction,
                                   int32_t movingFrame, PlayerState state) {
    std::lock_guard lock(mutex_);
    const auto it = players_.find(netId);
    if (it == players_.end()) {
        return false;
    }
    it->second.worldX = worldX;
    it->second.worldY = worldY;
    it->second.x = playerTileX(worldX);
    it->second.y = playerTileY(worldY);
    it->second.direction = direction;
    it->second.movingFrame = movingFrame;
    it->second.state = state;
    return true;
}

void PlayerManager::updateAppearance(int32_t netId,
                                     const std::array<uint32_t, clothingSlot::kCount>& ids,
                                     std::optional<uint32_t> skinColor) {
    std::lock_guard lock(mutex_);
    const auto it = players_.find(netId);
    if (it == players_.end()) {
        return;
    }
    it->second.clothing = ids;
    for(size_t slot=0;slot<it->second.equipment.size();++slot)
        it->second.equipment[slot]=static_cast<uint16_t>(ids[slot]);
    if(skinColor) it->second.skinColor=*skinColor;
}

std::optional<std::array<uint32_t, clothingSlot::kCount>> PlayerManager::clothingSnapshot(int32_t netId) const {
    const std::lock_guard lock(mutex_);
    const auto it=players_.find(netId);
    return it==players_.end()?std::nullopt:std::optional{it->second.clothing};
}

void PlayerManager::updateEquipment(int32_t netId, size_t slot, uint16_t itemId) {
    std::lock_guard lock(mutex_);
    if (slot >= 7) {
        return;
    }
    const auto it = players_.find(netId);
    if (it == players_.end()) {
        return;
    }
    it->second.equipment[slot] = itemId;
}

const Player* PlayerManager::find(int32_t netId) const {
    std::lock_guard lock(mutex_);
    const auto it = players_.find(netId);
    return it == players_.end() ? nullptr : &it->second;
}

Player* PlayerManager::find(int32_t netId) {
    std::lock_guard lock(mutex_);
    const auto it = players_.find(netId);
    return it == players_.end() ? nullptr : &it->second;
}

const Player* PlayerManager::find(std::string_view name) const {
    std::lock_guard lock(mutex_);
    for (const auto& [netId, player] : players_) {
        static_cast<void>(netId);
        if (player.name == name) {
            return &player;
        }
    }
    return nullptr;
}

const Player* PlayerManager::local() const { return find(localNetId()); }

std::optional<Player> PlayerManager::playerSnapshot(int32_t netId) const {
    const std::lock_guard lock(mutex_);
    const auto found=players_.find(netId);
    if(found==players_.end()) return std::nullopt;
    return found->second;
}

std::optional<Player> PlayerManager::playerSnapshot(std::string_view name) const {
    const std::lock_guard lock(mutex_);
    for(const auto& [id,player]:players_) {
        static_cast<void>(id);
        if(player.name==name) return player;
    }
    return std::nullopt;
}

std::vector<Player> PlayerManager::playerSnapshots() const {
    const std::lock_guard lock(mutex_);
    std::vector<Player> result; result.reserve(players_.size());
    for(const auto& [id,player]:players_) {static_cast<void>(id);result.push_back(player);}
    return result;
}


int32_t PlayerManager::localNetId() const {
    std::lock_guard lock(mutex_);
    return localNetId_;
}

std::optional<PlayerManager::FollowTiles> PlayerManager::followTiles(std::string_view growId) const {
    if (growId.empty()) return std::nullopt;
    const std::lock_guard lock(mutex_);
    const auto local = players_.find(localNetId_);
    if (local == players_.end()) return std::nullopt;
    for (const auto& [id, player] : players_) {
        if (id == localNetId_ || id <= 0 || player.isLocal || player.invisible) continue;
        const auto name = colorStripped(player.name);
        if (std::equal(name.begin(), name.end(), growId.begin(), growId.end(),
                       [](unsigned char a, unsigned char b) { return std::tolower(a) == std::tolower(b); })) {
            return FollowTiles{local->second.x, local->second.y, player.x, player.y};
        }
    }
    return std::nullopt;
}

std::vector<int32_t> PlayerManager::playersAt(int32_t x, int32_t y) const {
    std::lock_guard lock(mutex_);
    std::vector<int32_t> out;
    for (const auto& [netId, player] : players_) {
        if (player.x == x && player.y == y) {
            out.push_back(netId);
        }
    }
    return out;
}

std::vector<const Player*> PlayerManager::snapshot() const {
    std::lock_guard lock(mutex_);
    std::vector<const Player*> out;
    out.reserve(players_.size());
    for (const auto& [netId, player] : players_) {
        static_cast<void>(netId);
        out.push_back(&player);
    }
    return out;
}

std::vector<PlayerManager::RosterEntry> PlayerManager::rosterSnapshot() const {
    std::lock_guard lock(mutex_);
    std::vector<RosterEntry> roster;
    roster.reserve(players_.size());
    for (const auto& [netId, player] : players_) {
        roster.push_back({netId, player.userId, player.name, player.x, player.y,
                          player.state, player.isLocal});
    }
    return roster;
}

size_t PlayerManager::size() const {
    std::lock_guard lock(mutex_);
    return players_.size();
}

} // namespace zephyr::game
