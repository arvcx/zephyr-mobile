#pragma once

// A* pathfinding over the parsed world grid.

#include <cstdint>
#include <string>
#include <vector>

#include "Core/Error.hpp"
#include "Game/World/World.hpp"

namespace zephyr::bot {

using core::Error;
using core::ErrorCode;
using core::Result;
using core::Status;

struct PathNode {
    int32_t x = 0;
    int32_t y = 0;
};

struct PathRequest {
    int32_t startX = 0;
    int32_t startY = 0;
    int32_t goalX = 0;
    int32_t goalY = 0;
    bool allowDiagonal = true;
    bool avoidTilesWithItems = false;   ///< harvest: step over items instead of onto them
    uint16_t itemToAvoid = 0;           ///< used together with avoidTilesWithItems
    size_t maxNodes = 20000;            ///< safety valve for huge worlds
    /// Mori-style: 4 directions only, and each step checks the direction of
    /// travel, not just the destination (a one-way tile, a platform you cannot
    /// drop through). The default 8-direction search uses `isWalkable` alone.
    /// A click-driven walk sets this; the farming/script walk does not.
    bool directional = false;
};

struct PathResult {
    std::vector<PathNode> nodes;
    int32_t exploredNodes = 0;
    uint64_t durationMs = 0;
    [[nodiscard]] bool empty() const { return nodes.empty(); }
    [[nodiscard]] std::string describe() const;
};

class Pathfinder {
public:
    /// Finds a path from start to goal. Returns PATHFIND_FAILED when the goal
    /// is unreachable or outside the world.
    static core::Result<PathResult> find(const game::World& world, const PathRequest& request);

    /// Mori's variant: 4-way A* where each candidate step is gated on the
    /// direction of travel through `World::canTraverse`. Diagonal moves are
    /// refused, corner-cutting is structural rather than a special case, and a
    /// one-way or platform tile behaves the way it does in the game. Used by
    /// the click-to-walk path so a click obeys the same movement rules the
    /// server enforces. `find` stays as-is for automation.
    ///
    /// `digThroughBlocks` lets a route cross a tile a fist punch can clear
    /// (`World::isDiggable`, i.e. dirt and rock but not bedrock) at a cost of
    /// `kDigCost` steps, so a short detour is still preferred over digging. The
    /// caller is the one that has to break the tile; this only plans the route.
    static core::Result<PathResult> findDirectional(const game::World& world,
                                                    int32_t startX, int32_t startY, int32_t goalX,
                                                    int32_t goalY, size_t maxNodes = 20000,
                                                    bool digThroughBlocks = false);
    /// What one dug step costs against a walk step (1). Digging is a punch plus
    /// the walk into the cleared tile, on two separate pacer clocks, so it is
    /// priced above any detour shorter than this.
    static constexpr int64_t kDigCost = 20;

    /// Convenience wrapper: true when a walkable tile sits next to the target,
    /// which is all the bot needs for punch/place style farming.
    static bool isAdjacent(const game::World& world, int32_t fromX, int32_t fromY, int32_t toX,
                           int32_t toY);

    /// BFS over a bounded radius, used by the UI to highlight reachable tiles.
    static std::vector<PathNode> reachable(const game::World& world, int32_t x, int32_t y,
                                           int32_t radius, bool allowBlockedOrigin = false);
};

} // namespace zephyr::bot
