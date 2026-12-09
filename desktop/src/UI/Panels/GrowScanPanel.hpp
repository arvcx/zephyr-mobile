#pragma once

// GrowScan: a scan of the selected bot's loaded world.
//
// Blocks per layer with counts, every floating stack with its nearest position
// and distance, gems called out, and the world/account summary. The scan itself
// lives in Game/World/WorldScan (no ImGui) so it can be tested.

#include <cstdint>
#include <string>
#include <vector>

#include "Game/World/WorldScan.hpp"
#include "UI/PanelContext.hpp"

namespace zephyr::bot {
class Bot;
}

namespace zephyr::core {
struct AppContext;
} // namespace zephyr::core

namespace zephyr::ui {

class GrowScanPanel {
public:
    /// `embedded` draws the body into the caller's window instead of opening a
    /// page child, so the bot detail page can host it as a sub-tab.
    void draw(PanelContext& context, bool embedded = false);

private:
    /// Rescans when the bot/world changed, Refresh was pressed, or the
    /// auto-refresh interval elapsed.
    void refreshIfDue(zephyr::bot::Bot& bot);
    void drawToolbar(core::AppContext& app);
    void drawFilters(core::AppContext& app);
    void drawBlocks();
    void drawFloating(zephyr::bot::Bot& bot);

    void rebuildView(int sortColumn, bool ascending);

    zephyr::game::WorldScanResult scan_;
    bool hasScan_ = false;
    uint32_t scannedBotId_ = 0;
    std::string scannedWorld_;
    int32_t scannedW_ = 0;
    int32_t scannedH_ = 0;
    /// World revision and player count at the last scan. A rescan only happens
    /// when one of them moved: a full pass over a large world is milliseconds on
    /// the UI thread, and a one-second timer used to pay it for nothing.
    uint64_t scannedRevision_ = 0;
    uint32_t scannedPlayers_ = 0;
    double lastScanAt_ = 0.0;
    bool autoRefresh_ = true;
    bool forceScan_ = false;

    int subTab_ = 0;  ///< 0 Blocks, 1 Floating
    int layer_ = 0;   ///< 0 both, 1 foreground, 2 background
    std::string query_;
    bool onlyGems_ = false;
    /// Set once the panel has read its settings from the configuration file.
    bool settingsSeeded_ = false;

    /// Filtered block rows and the inputs the list was built from: a scan or a
    /// filter/sort change rebuilds it, a plain frame reuses it.
    std::vector<const zephyr::game::ScanBlock*> view_;
    size_t scanGeneration_ = 0;
    size_t viewForGeneration_ = static_cast<size_t>(-1);
    std::string viewQuery_;
    int viewLayer_ = -1;
    int viewSort_ = -2;
    bool viewAscending_ = true;
};

} // namespace zephyr::ui
