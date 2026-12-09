#include "Bot/Pathfinding/Pathfinder.hpp"

#include <algorithm>
#include <chrono>
#include <queue>
#include <unordered_map>

namespace zephyr::bot {

namespace {

int64_t packKey(int32_t x, int32_t y) {
    return (static_cast<int64_t>(x) << 32) | static_cast<uint32_t>(y);
}

struct QueueEntry {
    int32_t x = 0;
    int32_t y = 0;
    int64_t cost = 0;   ///< f = g + h
    int64_t heuristic = 0;  ///< h alone, for the tie-break
};

struct QueueCompare {
    /// Lowest f first; among equal f, the node closest to the goal wins. Both
    /// references order it this way (Mori `astar.rs`, nxrth `pathfind.cpp`), and
    /// it is not cosmetic: an open world has a wide band of equal-cost routes, so
    /// without the tie-break the search floods the band instead of following the
    /// route (measured 1873 expansions for a 100-step walk before this).
    bool operator()(const QueueEntry& a, const QueueEntry& b) const {
        if (a.cost != b.cost) {
            return a.cost > b.cost;
        }
        return a.heuristic > b.heuristic;
    }
};

bool tileBlocked(const game::World& world, const PathRequest& request, int32_t x, int32_t y) {
    if (!world.inBounds(x, y)) {
        return true;
    }
    const game::Tile& tile = world.tileAt(x, y);
    if (request.avoidTilesWithItems && tile.foreground == request.itemToAvoid) {
        return true;
    }
    return !world.isWalkable(x, y);
}

} // namespace

std::string PathResult::describe() const {
    if (nodes.empty()) {
        return "no path";
    }
    return std::to_string(nodes.size()) + " step(s), " + std::to_string(exploredNodes) +
           " node(s) explored in " + std::to_string(durationMs) + "ms";
}

core::Result<PathResult> Pathfinder::find(const game::World& world, const PathRequest& request) {
    const auto started = std::chrono::steady_clock::now();

    if (!world.loaded()) {
        return Error(ErrorCode::WORLD_NOT_LOADED, "pathfinding needs a loaded world");
    }
    if (!world.inBounds(request.startX, request.startY)) {
        return Error(ErrorCode::INVALID_ARGUMENT, "path start is outside the world");
    }
    if (!world.inBounds(request.goalX, request.goalY)) {
        return Error(ErrorCode::INVALID_ARGUMENT, "path goal is outside the world");
    }

    PathResult result;
    if (request.startX == request.goalX && request.startY == request.goalY) {
        result.nodes.push_back(PathNode{request.goalX, request.goalY});
        return result;
    }

    // The goal tile itself may hold an item (farming); reach any neighbour.
    int32_t goalX = request.goalX;
    int32_t goalY = request.goalY;
    if (tileBlocked(world, request, goalX, goalY)) {
        bool foundNeighbour = false;
        for (int dy = -1; dy <= 1 && !foundNeighbour; ++dy) {
            for (int dx = -1; dx <= 1; ++dx) {
                if (dx == 0 && dy == 0) {
                    continue;
                }
                if (!tileBlocked(world, request, request.goalX + dx, request.goalY + dy)) {
                    goalX = request.goalX + dx;
                    goalY = request.goalY + dy;
                    foundNeighbour = true;
                    break;
                }
            }
        }
        if (!foundNeighbour) {
            return Error(ErrorCode::PATHFIND_FAILED, "no walkable tile next to the goal")
                .with("goal", std::to_string(request.goalX) + ',' + std::to_string(request.goalY));
        }
    }

    // Octile heuristic in the same 10/14 units as the step costs below:
    // 14*min + 10*(max - min), which simplifies to 10*(dx + dy) - 6*diagonal.
    // Both references use this shape (Mori `src/astar.rs::calculate_h`, nxrth
    // `src/world/pathfind.cpp:calculate_h`).
    //
    // This used to be `(dx + dy) + (14 - 2*10) * diagonal`, i.e. one tenth of the
    // step scale and negative on a diagonal step. That is still admissible, so
    // the paths were optimal, but the estimate guided nothing: f was almost g, so
    // A* degenerated toward Dijkstra and explored a large part of the world. On a
    // 200x150 world a long walk could reach the node budget and report "no path"
    // for a route that existed.
    const auto heuristic = [](int x, int y, int targetX, int targetY) -> int64_t {
        const int dx = std::abs(x - targetX);
        const int dy = std::abs(y - targetY);
        const int diagonal = std::min(dx, dy);
        return static_cast<int64_t>(10 * (dx + dy) - 6 * diagonal);
    };

    std::priority_queue<QueueEntry, std::vector<QueueEntry>, QueueCompare> open;
    std::unordered_map<int64_t, int64_t> cameFrom;
    std::unordered_map<int64_t, int64_t> bestCost;

    const int64_t startKey = packKey(request.startX, request.startY);
    open.push(QueueEntry{request.startX, request.startY, 0, 0});
    bestCost[startKey] = 0;

    constexpr int8_t kDirections[8][2] = {{1, 0},  {-1, 0}, {0, 1},  {0, -1},
                                          {1, 1},  {1, -1}, {-1, 1}, {-1, -1}};

    while (!open.empty()) {
        const QueueEntry current = open.top();
        open.pop();
        const int64_t currentKey = packKey(current.x, current.y);
        const auto known = bestCost.find(currentKey);
        if (known != bestCost.end() && current.cost > known->second + heuristic(current.x, current.y, goalX, goalY)) {
            continue; // stale entry
        }

        if (current.x == goalX && current.y == goalY) {
            // Reconstruct.
            int64_t key = currentKey;
            while (true) {
                result.nodes.push_back(PathNode{static_cast<int32_t>(key >> 32),
                                                static_cast<int32_t>(static_cast<uint32_t>(key))});
                const auto parent = cameFrom.find(key);
                if (parent == cameFrom.end()) {
                    break;
                }
                key = parent->second;
            }
            std::reverse(result.nodes.begin(), result.nodes.end());
            result.exploredNodes = static_cast<int32_t>(bestCost.size());
            result.durationMs = static_cast<uint64_t>(
                std::chrono::duration_cast<std::chrono::milliseconds>(
                    std::chrono::steady_clock::now() - started)
                    .count());
            return result;
        }

        ++result.exploredNodes;
        if (result.exploredNodes > static_cast<int32_t>(request.maxNodes)) {
            return Error(ErrorCode::PATHFIND_FAILED, "path search exceeded the node budget")
                .with("budget", std::to_string(request.maxNodes));
        }

        for (const auto& direction : kDirections) {
            const bool diagonal = direction[0] != 0 && direction[1] != 0;
            if (diagonal && !request.allowDiagonal) {
                continue;
            }
            const int32_t nextX = current.x + direction[0];
            const int32_t nextY = current.y + direction[1];
            if (tileBlocked(world, request, nextX, nextY)) {
                continue;
            }
            if (diagonal) {
                // No corner cutting: a diagonal step needs **both** orthogonal
                // neighbours open. Both references gate it this way (Mori
                // `astar.rs::process_neighbors`, nxrth `pathfind.cpp:219`); this
                // used to allow the step as long as one of the two was open,
                // which routes a walk through the corner of a solid tile.
                if (tileBlocked(world, request, current.x + direction[0], current.y) ||
                    tileBlocked(world, request, current.x, current.y + direction[1])) {
                    continue;
                }
            }

            const int64_t nextKey = packKey(nextX, nextY);
            const int64_t g = (known != bestCost.end() ? known->second : 0) + (diagonal ? 14 : 10);
            const auto existing = bestCost.find(nextKey);
            if (existing != bestCost.end() && existing->second <= g) {
                continue;
            }
            bestCost[nextKey] = g;
            cameFrom[nextKey] = currentKey;
            const int64_t h = heuristic(nextX, nextY, goalX, goalY);
            open.push(QueueEntry{nextX, nextY, g + h, h});
        }
    }

    return Error(ErrorCode::PATHFIND_FAILED, "no path to the goal")
        .with("start", std::to_string(request.startX) + ',' + std::to_string(request.startY))
        .with("goal", std::to_string(goalX) + ',' + std::to_string(goalY));
}

core::Result<PathResult> Pathfinder::findDirectional(const game::World& world, int32_t startX,
                                                     int32_t startY, int32_t goalX, int32_t goalY,
                                                     size_t maxNodes, bool digThroughBlocks) {
    const auto started = std::chrono::steady_clock::now();

    if (!world.loaded()) {
        return Error(ErrorCode::WORLD_NOT_LOADED, "pathfinding needs a loaded world");
    }
    if (!world.inBounds(startX, startY)) {
        return Error(ErrorCode::INVALID_ARGUMENT, "path start is outside the world")
            .with("start", std::to_string(startX) + ',' + std::to_string(startY))
            .with("world", std::to_string(world.width()) + 'x' + std::to_string(world.height()));
    }
    if (!world.inBounds(goalX, goalY)) {
        return Error(ErrorCode::INVALID_ARGUMENT, "path goal is outside the world");
    }

    PathResult result;
    if (startX == goalX && startY == goalY) {
        result.nodes.push_back(PathNode{goalX, goalY});
        return result;
    }
    // The destination itself has to be standable. Mori returns "no path" for a
    // blocked goal rather than retargeting a neighbour, and a click on a block
    // should say so instead of silently walking next to it. The one exception is
    // a block the fist can clear: clicking a dirt tile means "put me there", and
    // the dig that gets there is the caller's job.
    if (!world.isWalkable(goalX, goalY) &&
        !(digThroughBlocks && world.isDiggable(goalX, goalY))) {
        return Error(ErrorCode::PATHFIND_FAILED, "the target tile is not walkable")
            .with("goal", std::to_string(goalX) + ',' + std::to_string(goalY));
    }

    constexpr int8_t kDirections[4][2] = {{-1, 0}, {1, 0}, {0, -1}, {0, 1}};
    const auto heuristic = [](int32_t x, int32_t y, int32_t tx, int32_t ty) -> int64_t {
        return std::abs(x - tx) + std::abs(y - ty); // Manhattan, admissible for unit steps
    };

    std::priority_queue<QueueEntry, std::vector<QueueEntry>, QueueCompare> open;
    std::unordered_map<int64_t, int64_t> cameFrom;
    std::unordered_map<int64_t, int64_t> bestCost;

    open.push(QueueEntry{startX, startY, 0, 0});
    bestCost[packKey(startX, startY)] = 0;

    while (!open.empty()) {
        const QueueEntry current = open.top();
        open.pop();
        const int64_t currentKey = packKey(current.x, current.y);
        const auto known = bestCost.find(currentKey);
        if (known == bestCost.end()) {
            continue;
        }
        if (current.cost > known->second + heuristic(current.x, current.y, goalX, goalY)) {
            continue; // stale entry
        }

        if (current.x == goalX && current.y == goalY) {
            int64_t key = currentKey;
            while (true) {
                result.nodes.push_back(PathNode{static_cast<int32_t>(key >> 32),
                                                static_cast<int32_t>(static_cast<uint32_t>(key))});
                const auto parent = cameFrom.find(key);
                if (parent == cameFrom.end()) {
                    break;
                }
                key = parent->second;
            }
            std::reverse(result.nodes.begin(), result.nodes.end());
            result.exploredNodes = static_cast<int32_t>(bestCost.size());
            result.durationMs = static_cast<uint64_t>(
                std::chrono::duration_cast<std::chrono::milliseconds>(
                    std::chrono::steady_clock::now() - started)
                    .count());
            return result;
        }

        ++result.exploredNodes;
        if (result.exploredNodes > static_cast<int32_t>(maxNodes)) {
            return Error(ErrorCode::PATHFIND_FAILED, "path search exceeded the node budget")
                .with("budget", std::to_string(maxNodes));
        }

        for (const auto& direction : kDirections) {
            const int32_t nextX = current.x + direction[0];
            const int32_t nextY = current.y + direction[1];
            if (!world.inBounds(nextX, nextY)) {
                continue;
            }
            // The direction matters: canTraverse refuses a drop through a
            // platform and a one-way tile's blocked side, exactly as Mori's
            // is_tile_passable does with the move direction. A tile a punch can
            // clear is crossable at kDigCost, which keeps a detour cheaper than
            // digging through unless the block is genuinely in the way.
            int64_t stepCost = 1;
            if (!world.canTraverse(current.x, current.y, nextX, nextY)) {
                if (!digThroughBlocks || !world.isDiggable(nextX, nextY)) {
                    continue;
                }
                stepCost = kDigCost;
            } else if (direction[1] < 0 ||
                       (direction[0] != 0 && world.canTraverse(nextX, nextY, nextX, nextY + 1))) {
                // Prefer supported walks over climbing through empty space.
                stepCost = 3;
            }
            const int64_t nextKey = packKey(nextX, nextY);
            const int64_t g = known->second + stepCost;
            const auto existing = bestCost.find(nextKey);
            if (existing != bestCost.end() && existing->second <= g) {
                continue;
            }
            bestCost[nextKey] = g;
            cameFrom[nextKey] = currentKey;
            const int64_t h = heuristic(nextX, nextY, goalX, goalY);
            open.push(QueueEntry{nextX, nextY, g + h, h});
        }
    }

    return Error(ErrorCode::PATHFIND_FAILED, "no path to the goal")
        .with("start", std::to_string(startX) + ',' + std::to_string(startY))
        .with("goal", std::to_string(goalX) + ',' + std::to_string(goalY));
}

bool Pathfinder::isAdjacent(const game::World& world, int32_t fromX, int32_t fromY, int32_t toX,
                            int32_t toY) {
    const int dx = std::abs(fromX - toX);
    const int dy = std::abs(fromY - toY);
    if (dx > 1 || dy > 1) {
        return false;
    }
    return world.inBounds(toX, toY);
}

std::vector<PathNode> Pathfinder::reachable(const game::World& world, int32_t x, int32_t y,
                                            int32_t radius, bool allowBlockedOrigin) {
    std::vector<PathNode> out;
    if (!world.inBounds(x, y) || radius < 0 || (!allowBlockedOrigin && !world.isWalkable(x, y))) {
        return out;
    }
    // A flood fill, four way. The previous version answered "walkable and inside
    // the square", which calls every tile behind a wall reachable; four way
    // because that is the movement rule a step obeys (findDirectional), and a
    // radius in steps only means something if it is counted along a path.
    const size_t width = static_cast<size_t>(world.width());
    const size_t height = static_cast<size_t>(world.height());
    std::vector<uint8_t> seen(width * height, 0);
    struct Node {
        int32_t x;
        int32_t y;
        int32_t distance;
    };
    std::vector<Node> queue;
    queue.push_back(Node{x, y, 0});
    seen[static_cast<size_t>(y) * width + static_cast<size_t>(x)] = 1;
    static constexpr int32_t kSteps[4][2] = {{0, -1}, {0, 1}, {-1, 0}, {1, 0}};
    for (size_t head = 0; head < queue.size(); ++head) {
        const Node node = queue[head];
        out.push_back(PathNode{node.x, node.y});
        if (node.distance >= radius) {
            continue;
        }
        for (const auto& step : kSteps) {
            const int32_t nx = node.x + step[0];
            const int32_t ny = node.y + step[1];
            if (!world.inBounds(nx, ny) || !world.canTraverse(node.x, node.y, nx, ny)) {
                continue;
            }
            uint8_t& mark = seen[static_cast<size_t>(ny) * width + static_cast<size_t>(nx)];
            if (mark != 0) {
                continue;
            }
            mark = 1;
            queue.push_back(Node{nx, ny, node.distance + 1});
        }
    }
    return out;
}

} // namespace zephyr::bot
