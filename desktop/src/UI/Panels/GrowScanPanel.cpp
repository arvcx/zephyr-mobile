#include "UI/Panels/GrowScanPanel.hpp"

#include "UI/PanelSettings.hpp"

#include <algorithm>
#include <cctype>
#include <cstdio>
#include <string>
#include <unordered_map>
#include <utility>
#include <vector>

#include <imgui.h>

#include "Bot/Bot.hpp"
#include "Bot/BotManager.hpp"
#include "Core/Application.hpp"
#include "Game/Players/Player.hpp"
#include "UI/Components/DataTable.hpp"
#include "UI/UIChrome.hpp"
#include "UI/UINotify.hpp"
#include "UI/UITheme.hpp"
#include "UI/UIIcons.hpp"
#include "UI/UIWidgets.hpp"

namespace zephyr::ui {

namespace {

std::string lowered(std::string_view text) {
    std::string out(text);
    std::transform(out.begin(), out.end(), out.begin(),
                   [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
    return out;
}

std::string blockName(const zephyr::game::ScanBlock& block) {
    return block.name.empty() ? ("unknown item #" + std::to_string(block.id)) : block.name;
}

std::string shareOf(const zephyr::game::WorldScanSummary& summary, uint32_t count) {
    if (summary.tilesScanned == 0) {
        return "-";
    }
    char buffer[32];
    std::snprintf(buffer, sizeof(buffer), "%.1f%%",
                  100.0 * static_cast<double>(count) / static_cast<double>(summary.tilesScanned));
    return buffer;
}

/// One row of the Floating tab: every stack of an item id collapsed into a group,
/// positioned by its nearest stack. scanWorld returns stacks nearest-first, so
/// the first stack seen for an id is its nearest one.
struct DropGroup {
    uint16_t id = 0;
    std::string name;
    uint32_t stacks = 0;
    uint64_t amount = 0;
    int32_t tileX = 0;
    int32_t tileY = 0;
    int32_t distanceTiles = 0;
    bool isGem = false;
};

std::vector<DropGroup> groupDrops(const zephyr::game::WorldScanResult& scan) {
    std::vector<DropGroup> groups;
    std::unordered_map<uint16_t, size_t> indexOf;
    for (const zephyr::game::ScanDrop& drop : scan.drops) {
        const auto found = indexOf.find(drop.id);
        if (found == indexOf.end()) {
            DropGroup group;
            group.id = drop.id;
            group.name = drop.name;
            group.tileX = drop.tileX;
            group.tileY = drop.tileY;
            group.distanceTiles = drop.distanceTiles;
            group.isGem = drop.isGem;
            indexOf.emplace(drop.id, groups.size());
            groups.push_back(std::move(group));
        }
        DropGroup& group = groups[indexOf[drop.id]];
        ++group.stacks;
        group.amount += drop.count;
    }
    return groups;
}

} // namespace

void GrowScanPanel::draw(PanelContext& context, bool embedded) {
    core::AppContext& app = *context.app;
    zephyr::bot::Bot* bot = nullptr;
    if (app.bots != nullptr && context.selectedBotId != 0) {
        bot = app.bots->find(context.selectedBotId);
    }

    if (!settingsSeeded_) {
        // The two view preferences of this page, read from the file once so
        // the page opens the way it was left.
        autoRefresh_ = configBool(app, "ui.growscan_auto", autoRefresh_);
        onlyGems_ = configBool(app, "ui.growscan_only_gems", onlyGems_);
        settingsSeeded_ = true;
    }

    if (embedded || beginPanelPage("growscan_page")) {
        const auto showEmpty = [&context](const char* title, Page page, const char* label) {
            emptyState(title, {}, icon::ViewError, label, [&context, page] {
                context.requestPage = static_cast<int>(page);
            });
        };
        if (bot == nullptr) {
            if (app.bots == nullptr || app.bots->count() == 0) {
                showEmpty("No bots", Page::Bots, "Open Bots");
            } else {
                showEmpty("No bot selected", Page::Bots, "Open Bots");
            }
        } else if (!bot->hasWorld()) {
            if (!zephyr::bot::isOnline(bot->state())) {
                showEmpty("Bot is not connected", Page::Bots, "Open Bots");
            } else {
                showEmpty("No world loaded yet", Page::World, "Open World");
            }
        } else {
            refreshIfDue(*bot);
            drawToolbar(app);
            static const char* kTabs[] = {"Blocks", "Floating"};
            const int picked = sectionTabs("growscan_tabs", subTab_, kTabs, 2);
            if (picked >= 0) {
                subTab_ = picked;
            }
            drawFilters(app);
            if (subTab_ == 1) {
                drawFloating(*bot);
            } else {
                drawBlocks();
            }
        }
    }
    if (!embedded) {
        endPanelPage();
    }
}

void GrowScanPanel::refreshIfDue(zephyr::bot::Bot& bot) {
    const game::World& world = bot.world().world();
    const uint32_t players = static_cast<uint32_t>(bot.players().size());
    const bool keyChanged = !hasScan_ || bot.id() != scannedBotId_ ||
                            world.name() != scannedWorld_ || world.width() != scannedW_ ||
                            world.height() != scannedH_;
    const double now = ImGui::GetTime();
    // "Auto" means "follow the world", not "recount every second": the counter
    // bumps on every tile edit, drop and npc change, and the player count covers
    // what is not part of the world model. Manual Refresh still forces a pass.
    const bool worldChanged = world.revision() != scannedRevision_ ||
                              players != scannedPlayers_;
    const bool due = keyChanged || forceScan_ || (autoRefresh_ && worldChanged);
    if (!due) {
        return;
    }
    const game::Player* local = bot.localPlayer();
    scan_ = game::scanWorld(world, bot.items(), local != nullptr ? local->x : 0,
                            local != nullptr ? local->y : 0, players);
    hasScan_ = true;
    forceScan_ = false;
    lastScanAt_ = now;
    scannedBotId_ = bot.id();
    scannedWorld_ = world.name();
    scannedW_ = world.width();
    scannedH_ = world.height();
    scannedRevision_ = world.revision();
    scannedPlayers_ = players;
    ++scanGeneration_;
}

void GrowScanPanel::drawToolbar(core::AppContext& app) {
    if (beginToolbarRow("growscan_toolbar")) {
        ImGui::AlignTextToFramePadding();
        textEllipsized(icon::label(icon::World, scannedWorld_.c_str()),
                       ImGui::GetContentRegionAvail().x * 0.4f);
        ImGui::SameLine();
        mutedText(std::to_string(scannedW_) + " × " + std::to_string(scannedH_));

        ImGui::SameLine(0.0f, space(4));
        if (actionButton(icon::Refresh, "Refresh", true, "Scan the loaded world again", 0,
                         0.0f, ButtonVariant::Primary)) {
            forceScan_ = true;
        }

        ImGui::SameLine();
        if (toggleSwitch("growscan_auto", "Auto", autoRefresh_,
                         toggleSwitchWidth("Auto"))) {
            persistBool(app, "ui.growscan_auto", autoRefresh_);
        }
        setTooltip("Rescan whenever the world changes (a tile, a drop, an npc or the player "
                   "count). Nothing changes, nothing is recounted.");
    }
    endToolbarRow();
}

void GrowScanPanel::drawFilters(core::AppContext& app) {
    if (beginToolbarRow("growscan_filters")) {
        searchInput("growscan_query", query_, "Filter by item name or ID");
        ImGui::SameLine();
        if (subTab_ == 1) {
            if (toggleSwitch("growscan_only_gems", "Only gems", onlyGems_,
                             toggleSwitchWidth("Only gems"))) {
                persistBool(app, "ui.growscan_only_gems", onlyGems_);
            }
            setTooltip("Show only the gem drops");
        } else {
            ImGui::SetNextItemWidth(150.0f);
            static const char* kLayers[] = {"All layers", "Foreground", "Background"};
            ImGui::Combo("##growscan_layer", &layer_, kLayers, 3);
            setTooltip("Count foreground blocks, background blocks, or both");
        }
    }
    endToolbarRow();
}


void GrowScanPanel::rebuildView(int sortColumn, bool ascending) {
    view_.clear();
    const std::string needle = lowered(query_);
    const auto append = [&](const std::vector<game::ScanBlock>& rows) {
        for (const game::ScanBlock& row : rows) {
            if (layer_ == 1 && row.background) {
                continue;
            }
            if (layer_ == 2 && !row.background) {
                continue;
            }
            if (!needle.empty() && lowered(row.name).find(needle) == std::string::npos &&
                std::to_string(row.id) != query_) {
                continue;
            }
            view_.push_back(&row);
        }
    };
    append(scan_.foreground);
    append(scan_.background);

    if (sortColumn >= 0) {
        std::stable_sort(view_.begin(), view_.end(), [&](const auto* a, const auto* b) {
            switch (sortColumn) {
            case 0: // id
                return ascending ? a->id < b->id : a->id > b->id;
            case 1: { // name
                const int compared = _stricmp(a->name.c_str(), b->name.c_str());
                return ascending ? compared < 0 : compared > 0;
            }
            case 2: // layer
                return ascending ? a->background < b->background : a->background > b->background;
            case 3: // count
            case 4: // share (same order as count)
                return ascending ? a->count < b->count : a->count > b->count;
            default:
                return false;
            }
        });
    }
    viewForGeneration_ = scanGeneration_;
    viewQuery_ = query_;
    viewLayer_ = layer_;
    viewSort_ = sortColumn;
    viewAscending_ = ascending;
}

void GrowScanPanel::drawBlocks() {
    DataTable table("##growscan_blocks",
                    {{"ID", 54.0f, false, true, true, false},
                     {"Item", 0.0f, true, true, false, false},
                     {"Layer", 42.0f, false, true, false, false},
                     {"Count", 64.0f, false, true, true, false},
                     {"Share", 60.0f, false, true, true, false}},
                    ImGuiTableFlags_BordersInnerH | ImGuiTableFlags_RowBg |
                        ImGuiTableFlags_SizingFixedFit | ImGuiTableFlags_ScrollY);

    // Read the sort before begin(): the header click that changed it happened on
    // the previous frame, and the view has to be rebuilt in that order.
    const int sortColumn = table.sortedColumn();
    const bool ascending = table.ascending();
    if (viewForGeneration_ != scanGeneration_ || viewQuery_ != query_ ||
        viewLayer_ != layer_ || viewSort_ != sortColumn || viewAscending_ != ascending) {
        rebuildView(sortColumn, ascending);
    }

    if (view_.empty()) {
        emptyState("No matching blocks");
        return;
    }
    if (table.begin(ImVec2(0.0f, ImGui::GetContentRegionAvail().y))) {
        for (const game::ScanBlock* row : view_) {
            if (!table.nextRow()) continue;
            const std::string id = std::to_string(row->id);
            table.textCell(0, id, StatusKind::Idle);
            if (ImGui::IsItemHovered()) {
                setTooltip("Click to copy ID");
                if (ImGui::IsMouseClicked(ImGuiMouseButton_Left)) {
                    ImGui::SetClipboardText(id.c_str());
                    notify("Copied item ID " + id, StatusKind::Success);
                }
            }
            table.textCell(1, blockName(*row));
            table.textCell(2, row->background ? "BG" : "FG", StatusKind::Idle);
            table.numberCell(3, std::to_string(row->count));
            table.numberCell(4, shareOf(scan_.summary, row->count));
        }
    }
    table.end();
}

void GrowScanPanel::drawFloating(zephyr::bot::Bot& bot) {
    static_cast<void>(bot);
    std::vector<DropGroup> groups = groupDrops(scan_);
    const std::string needle = lowered(query_);
    groups.erase(std::remove_if(groups.begin(), groups.end(),
                                [&](const DropGroup& group) {
                                    if (onlyGems_ && !group.isGem) {
                                        return true;
                                    }
                                    if (needle.empty()) {
                                        return false;
                                    }
                                    return lowered(group.name).find(needle) == std::string::npos &&
                                           std::to_string(group.id) != query_;
                                }),
                 groups.end());

    if (groups.empty()) {
        if (scan_.drops.empty()) {
            emptyState("Nothing on the floor");
        } else {
            mutedText("No drops match the filter");
        }
        return;
    }

    DataTable table("##growscan_drops",
                    {{"ID", 54.0f, false, true, true, false},
                     {"Item", 0.0f, true, true, false, false},
                     {"Stacks", 66.0f, false, true, true, false},
                     {"Amount", 76.0f, false, true, true, false},
                     {"Nearest", 84.0f, false, true, false, false},
                     {"Distance", 76.0f, false, true, true, false}},
                    ImGuiTableFlags_BordersInnerH | ImGuiTableFlags_RowBg |
                        ImGuiTableFlags_SizingFixedFit | ImGuiTableFlags_ScrollY);
    if (table.begin(ImVec2(0.0f, ImGui::GetContentRegionAvail().y))) {
        for (const DropGroup& group : groups) {
            ImGui::PushID(static_cast<int>(group.id));
            if (table.nextRow()) {
                const StatusKind kind = group.isGem ? StatusKind::Warning : StatusKind::Neutral;
                table.textCell(0, std::to_string(group.id), kind);
                const float nameWidth = table.nextColumn(1);
                const std::string label = ellipsize(group.name.empty()
                                                        ? ("unknown item #" +
                                                           std::to_string(group.id))
                                                        : group.name,
                                                    nameWidth);
                ImGui::TextUnformatted(label.c_str());
                if (group.name.empty() && ImGui::IsItemHovered()) {
                    setTooltip("The item catalogue does not know this ID");
                }
                table.numberCell(2, std::to_string(group.stacks));
                table.numberCell(3, std::to_string(group.amount));
                table.textCell(4, std::to_string(group.tileX) + "," + std::to_string(group.tileY),
                               kind);
                table.numberCell(5, std::to_string(group.distanceTiles) + "t");
            }
            ImGui::PopID();
        }
    }
    table.end();
}

} // namespace zephyr::ui
