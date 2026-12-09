#pragma once

#include <array>
#include <functional>
#include <memory>
#include <mutex>
#include <optional>
#include <unordered_set>
#include <utility>

#include "Bot/Automation/AutomationManager.hpp"
#include "Bot/Farming/FarmingEngine.hpp"

namespace zephyr::bot {

struct DirtFarmCrew;
struct DirtFarmSharing;
class DirtFarmTask;

class DirtFarmTeam {
public:
    DirtFarmTeam(size_t workers, std::function<void(Bot&)> completion = {});

private:
    friend class DirtFarmTask;
    const size_t workers_;
    size_t remainingBuild_;
    size_t remainingCleanup_;
    bool buildFailed_ = false;
    std::function<void(Bot&)> completion_;
    std::shared_ptr<DirtFarmSharing> sharing_;
    std::mutex mutex_;
    std::optional<int32_t> firstRow_;
    std::array<const DirtFarmTask*, 2> shaftOwner_{};
    std::array<bool, 2> shaftReady_{};
};

class DirtFarmTask final : public AutomationTask {
public:
    using Completion = std::function<void(Bot&)>;
    explicit DirtFarmTask(Completion completion = {}, bool layered = false)
        : completion_(std::move(completion)), layered_(layered) {}
    DirtFarmTask(std::shared_ptr<DirtFarmTeam> team, size_t worker)
        : layered_(true), team_(std::move(team)), worker_(worker) {}
    ~DirtFarmTask() override;

    static constexpr const char* kName = "dirt-farm";
    const char* name() const override { return kName; }
    core::Status start(Bot& bot) override;
    TaskState update(Bot& bot, uint64_t now) override;
    void stop(Bot& bot) override;
    bool restartable() const override { return false; }
    bool resumesAfterDisconnect() const override { return true; }

private:
    Completion completion_;
    bool layered_;
    enum class Phase { Build, Lower, GatherDirt, GatherSeed, Sow, Harvest, GatherHarvest, Respawn, Upper, Cleanup, Done };
    enum class Work { Clear, ClearBackground, RecordPlantSite, Plant, Harvest, Build, PrepareFloor, RepairFloor, Enter };
    struct TileWork {
        int32_t x;
        int32_t y;
        Work kind;
        size_t nextSection = 0;
    };

    core::Status planLayers(Bot& bot);
    int claimLane();
    void releaseLane();
    bool waitForShaft(Bot& bot);
    void finishTeamWork(Bot& bot);
    TaskState finishBuild(Bot& bot, uint64_t now);
    TaskState cleanupInventory(Bot& bot, uint64_t now);
    bool receiveSharedDirt(Bot& bot, uint64_t now);
    void offerSharedDirt(Bot& bot, uint64_t now, size_t unfinished);
    size_t teamRowOwner(int32_t y) const;
    TaskState updateLayers(Bot& bot, uint64_t now);
    void orderUpperRow(const Bot& bot, bool afterRestock);
    void orderCropsByReach(const Bot& bot, std::vector<TileWork>& crops);
    TaskState collectFloating(Bot& bot, uint16_t item, uint64_t now, bool split);
    TaskState doWork(Bot& bot, const TileWork& work, uint64_t now);
    void advanceWork(bool trackCrop = true);
    void resetWork();
    std::vector<TileWork> lower_;
    std::vector<TileWork> crops_;
    std::vector<TileWork> harvestTargets_;
    std::vector<TileWork> upper_;
    size_t workIndex_ = 0;
    size_t upperIndex_ = 0;
    size_t upperRowEnd_ = 0;
    size_t cropIndex_ = 0;
    GrowthClock growth_;
    int32_t doorX_ = -1;
    uint64_t respawnDeadline_ = 0;
    uint64_t firstPlantAt_ = 0;
    unsigned plantedForDirt_ = 0;
    bool sowAttempted_ = false;
    std::unordered_set<uint32_t> skippedDrops_;
    uint32_t pendingDropUid_ = 0;
    uint64_t dropWaitUntil_ = 0;
    uint64_t movementDeadline_ = 0;
    size_t bestPathSize_ = 0;
    Phase harvestReturn_ = Phase::Lower;
    bool waitingForHarvestDrop_ = false;
    bool waitingForLavaDrops_ = false;
    uint32_t lavaDropUid_ = 0;
    std::optional<std::pair<int32_t, int32_t>> stalledActionPosition_;
    size_t skippedWork_ = 0;
    std::shared_ptr<DirtFarmCrew> crew_;
    int lane_ = -1;
    std::shared_ptr<DirtFarmTeam> team_;
    std::shared_ptr<DirtFarmSharing> sharing_;
    size_t sharingSlot_ = 0;
    uint64_t nextSharePickup_ = 0;
    bool shareTried_ = false;
    std::unordered_set<uint32_t> existingShareDrops_;
    size_t worker_ = 0;
    size_t shaftEnd_ = 0;
    int32_t worldHeight_ = 0;

    std::string world_;
    int32_t width_ = 0;
    int32_t walkY_ = 0;
    int32_t column_ = 0;
    Phase phase_ = Phase::Build;
    int32_t direction_ = -1;
    uint16_t previousTile_ = 0;
    int32_t previousHealth_ = -1;
    unsigned attempts_ = 0;
    unsigned placementAttempts_ = 0;
    uint64_t nextActionAt_ = 0;
    uint64_t punchProgressDeadline_ = 0;
    bool workingOnRoof_ = false;
    bool buildFinished_ = false;
    bool cleanupFailed_ = false;
    size_t cleanupIndex_ = 0;
    uint64_t cleanupDeadline_ = 0;
};

} // namespace zephyr::bot
