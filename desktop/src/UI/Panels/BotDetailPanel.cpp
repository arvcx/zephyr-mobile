#include "UI/Panels/BotDetailPanel.hpp"

#include "Game/Items/CookingRecipes.hpp"
#include "Game/World/WorldScan.hpp"
#include "UI/Components/DataTable.hpp"
#include "UI/Components/WorldCanvas.hpp"
#include "UI/Panels/BotStatusText.hpp"
#include "UI/PanelSettings.hpp"
#include "UI/UIAsync.hpp"
#include "UI/UIIcons.hpp"
#include "UI/UIChrome.hpp"
#include "UI/UINotify.hpp"
#include "UI/UITheme.hpp"
#include "UI/UIWidgets.hpp"
#include "UI/UIFonts.hpp"

#include <algorithm>
#include <cctype>
#include <charconv>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <ctime>
#include <cstring>
#include <fstream>
#include <functional>
#include <limits>
#include <random>
#include <sstream>
#include <vector>

#include <imgui.h>
#include <imgui_internal.h>

#include "Bot/Automation/AutomationManager.hpp"
#include "Bot/Automation/AutoGeigerTask.hpp"
#include "Bot/Automation/AutoGhostTask.hpp"
#include "Bot/Automation/AutoCookTask.hpp"
#include "Bot/Automation/DirtFarmTask.hpp"
#include "Bot/Automation/AutoClearWorldTask.hpp"
#include "Bot/Automation/Presets.hpp"
#include "Bot/BotActions.hpp"
#include "Bot/BotProxyStatus.hpp"
#include "Bot/FleetState.hpp"
#include "Bot/BotManager.hpp"
#include "Bot/BotState.hpp"
#include "Bot/Farming/FarmingEngine.hpp"
#include "Bot/Pathfinding/Pathfinder.hpp"
#include "Core/Application.hpp"
#include "Core/Json.hpp"
#include "Core/Logger.hpp"
#include "Game/Text/ColorCodes.hpp"
#include "Game/World/WeatherType.hpp"
#include "Protocol/GameUpdatePacket.hpp"

namespace zephyr::ui {

namespace {

/// The colour a measured ping is drawn in. "not measured" is idle, not good:
/// zero means no sample has arrived yet, which is not the same as a fast link.
/// When a maximum is configured the colour tracks it â€” red at or past the limit
/// (that is the sample the disconnect fires on), yellow in the last quarter â€”
/// otherwise the thresholds are the ones a player would call good and bad.
StatusKind pingKind(uint32_t pingMs, uint32_t maxPingMs) {
    if (pingMs == 0) return StatusKind::Idle;
    const uint32_t limit = maxPingMs != 0 ? maxPingMs : 300;
    if (pingMs >= limit) return StatusKind::Error;
    if (pingMs * 4 >= limit * 3) return StatusKind::Warning;
    return StatusKind::Success;
}

bool toggleCookingOven(bot::BotConfig::CookingSettings& settings, const std::string& world,
                       bot::AutoCookTask::Position position) {
    if (settings.world != world) {
        if (!settings.world.empty()) {
            settings.cookX = -1;
            settings.cookY = -1;
        }
        settings.world = world;
        settings.ovens.clear();
    }
    if (std::erase(settings.ovens, position) != 0) return true;
    if (settings.ovens.size() >= bot::BotConfig::CookingSettings::kMaxOvens) return false;
    settings.ovens.push_back(position);
    return true;
}

bool automationToggle(const char* id, bool running, bool ready, const char* hint = nullptr) {
    bool enabled = running;
    ImGui::BeginDisabled(!running && !ready);
    const bool changed = toggleSwitch(id, "Enable", enabled);
    if (hint != nullptr) setTooltip(hint);
    ImGui::EndDisabled();
    return changed;
}

void randomWorldFields(bot::WorldSetupPlan& plan) {
    sectionHeader("Destination");
    toggleSwitch("random_world", "Find a random world", plan.randomWorld);
    if (!plan.randomWorld) return;
    const float fieldWidth = std::min(ImGui::GetContentRegionAvail().x * 0.56f, 220.0f);
    ImGui::SetNextItemWidth(fieldWidth);
    ImGui::SliderInt("Name length", &plan.nameLength, 5, 20, "%d letters",
                     ImGuiSliderFlags_AlwaysClamp);
    ImGui::SetNextItemWidth(fieldWidth);
    ImGui::SliderInt("Max attempts", &plan.maxAttempts, 1, 50, "%d",
                     ImGuiSliderFlags_AlwaysClamp);
    ImGui::Spacing();
    sectionHeader("Lock");
    ImGui::SetNextItemWidth(-1.0f);
    if (ImGui::BeginCombo("##random_lock", bot::setupLockName(plan.lock))) {
        constexpr std::array locks{bot::SetupLock::Small, bot::SetupLock::Big, bot::SetupLock::Huge,
                                   bot::SetupLock::World, bot::SetupLock::FirstWorld};
        for (const auto lock : locks) {
            if (ImGui::Selectable(bot::setupLockName(lock), plan.lock == lock)) plan.lock = lock;
            if (plan.lock == lock) ImGui::SetItemDefaultFocus();
        }
        ImGui::EndCombo();
    }
    if (plan.lock == bot::SetupLock::FirstWorld) {
        textField("reclaim_world", plan.reclaimWorld, "Lock source world or WORLD|DOORID", 0, -1.0f);
        if (!plan.reclaimWorld.empty()) {
            coloredText("If the backpack has no lock, the bot will break its My First World Lock in this world.",
                        StatusKind::Warning, true);
        }
    }
}

void worldSetupFields(bot::WorldSetupPlan& plan) {
    sectionHeader("Supplies");
    if (!plan.randomWorld) {
        toggleSwitch("place_small_lock", "Place Small Lock", plan.smallLock);
    }
    toggleSwitch("place_jammer", "Place Signal Jammer", plan.jammer);
    if (plan.needsStorage() || plan.canStockLock()) {
        textField("setup_storage", plan.storage, "Supplies World or WORLD|DOORID", 0, -1.0f);
    }
}

std::string worldSetupBlocker(const bot::Bot& bot, const bot::WorldSetupPlan& plan) {
    if (plan.needsStorage() && plan.storage.empty()) return "Enter the Supplies World.";
    if (!plan.randomWorld) {
        if (!bot.hasWorld() || bot.localPlayer() == nullptr) return "Join a world first.";
    } else {
        if (bot.state() != bot::BotState::Connected && bot.state() != bot::BotState::InWorld) {
            return "Connect the bot first.";
        }
        if (!bot.inventoryReceived()) return "Waiting for the backpack to load.";
        if (!bot.inventory().has(plan.lockItem())) {
            if (plan.canStockLock() && plan.storage.empty()) return "Enter the Supplies World for the selected lock.";
            if (!plan.canStockLock() && plan.reclaimWorld.empty()) return "Enter the source world for My First World Lock.";
        }
    }
    return {};
}

void drawWorldTeam(bot::BotManager& manager, const bot::Bot& leader, WorldAutomationTeam& team) {
    std::erase_if(team.helpers, [&](auto id) { return manager.find(id) == nullptr; });
    sectionHeader("Team");
    const auto label = team.helpers.empty() ? std::string("Only this bot") :
        std::to_string(team.helpers.size() + 1) + " bots selected";
    ImGui::SetNextItemWidth(-1.0f);
    if (ImGui::BeginCombo("##world_team", label.c_str())) {
        for (const auto* helper : manager.all()) {
            if (helper->id() == leader.id()) continue;
            const auto selected = std::ranges::find(team.helpers, helper->id());
            ImGui::PushID(static_cast<int>(helper->id()));
            if (ImGui::Selectable(helper->name().c_str(), selected != team.helpers.end(),
                                  ImGuiSelectableFlags_NoAutoClosePopups)) {
                if (selected == team.helpers.end()) team.helpers.push_back(helper->id());
                else team.helpers.erase(selected);
            }
            ImGui::PopID();
        }
        ImGui::EndCombo();
    }
    if (!team.helpers.empty()) mutedText("Grant helpers access if the destination is locked.", true);
}

void drawWorldAutomationSettings(bot::BotManager& bots, const bot::Bot& bot,
                                 bot::WorldSetupPlan& plan, WorldAutomationTeam& team, bool running) {
    ImGui::Separator();
    ImGui::BeginDisabled(running);
    const bool twoColumns = ImGui::GetContentRegionAvail().x >= 28.0f * ImGui::GetFontSize();
    if (twoColumns) {
        if (ImGui::BeginTable("##world_automation_settings", 2,
                              ImGuiTableFlags_SizingStretchSame | ImGuiTableFlags_BordersInnerV)) {
            ImGui::TableNextColumn();
            randomWorldFields(plan);
            ImGui::TableNextColumn();
            worldSetupFields(plan);
            ImGui::Spacing();
            drawWorldTeam(bots, bot, team);
            ImGui::EndTable();
        }
    } else {
        randomWorldFields(plan);
        ImGui::Spacing();
        worldSetupFields(plan);
        ImGui::Spacing();
        drawWorldTeam(bots, bot, team);
    }
    ImGui::EndDisabled();
}

bool worldHelperReady(bot::Bot& bot) {
    const auto state = bot.state();
    return (state == bot::BotState::Connected || state == bot::BotState::InWorld) && bot.automation()->idle();
}

std::string worldTeamBlocker(bot::BotManager& bots, const WorldAutomationTeam& team) {
    for (const auto id : team.helpers) {
        auto* bot = bots.find(id);
        if (bot && !worldHelperReady(*bot)) return bot->name() + " must be online and idle.";
    }
    return {};
}

bool worldTeamRunning(bot::BotManager& bots, const WorldAutomationTeam& team) {
    return std::ranges::any_of(team.participants, [&](const auto& member) {
        auto* bot = bots.find(member.botId);
        return bot && bot->automation()->hasTask(member.task.lock());
    });
}

void stopWorldTeam(bot::BotManager& bots, WorldAutomationTeam& team) {
    for (const auto& member : team.participants) {
        if (auto* bot = bots.find(member.botId)) {
            static_cast<void>(bot->automation()->cancelTask(member.task.lock()));
        }
    }
    team.participants.clear();
}

core::Status startWorldTeam(bot::BotManager& bots, bot::Bot& bot, WorldAutomationTeam& team,
                           const bot::WorldSetupPlan& setup, bot::TaskPtr work,
                           const std::function<bot::TaskPtr()>& helperWork) {
    team.participants.clear();
    if (team.helpers.empty()) {
        if (setup.enabled()) work = std::make_shared<bot::WorldSetupTask>(std::move(work), setup);
        return bot.automation()->enqueue(std::move(work), 1);
    }

    const auto blocker = worldTeamBlocker(bots, team);
    if (!blocker.empty()) return core::Error(core::ErrorCode::BOT_INVALID_STATE, blocker);
    auto leader = std::make_shared<bot::WorldSetupTask>(std::move(work), setup);
    const auto started = bot.automation()->enqueue(leader, 1);
    if (!started.isOk()) return started;
    team.participants.push_back({bot.id(), leader});
    for (const auto id : team.helpers) {
        auto* helper = bots.find(id);
        if (!helper || !worldHelperReady(*helper)) {
            stopWorldTeam(bots, team);
            return core::Error(core::ErrorCode::BOT_INVALID_STATE, "A selected helper is no longer available");
        }
        auto worker = std::make_shared<bot::WorldSetupTask>(helperWork(), leader);
        const auto queued = helper->automation()->enqueue(worker, 1);
        if (!queued.isOk()) {
            stopWorldTeam(bots, team);
            return queued;
        }
        team.participants.push_back({id, worker});
    }
    return core::Status::ok();
}

constexpr const char* kSubsystem = "ui.botdetail";
constexpr int kAutomationTabIndex = 4;
constexpr int kLogsTabIndex = 6;
constexpr int kWorldLogs = 1;
constexpr int kTrafficLogs = 2;

/// HH:MM:SS for a log line. Local time, because a user reading a log is
/// comparing it against their own clock, not the server's.
std::string formatLogClock(std::chrono::system_clock::time_point time) {
    const std::time_t seconds = std::chrono::system_clock::to_time_t(time);
    std::tm parts{};
#if defined(_WIN32)
    localtime_s(&parts, &seconds);
#else
    localtime_r(&seconds, &parts);
#endif
    char buffer[16] = {};
    std::strftime(buffer, sizeof(buffer), "%H:%M:%S", &parts);
    return buffer;
}

/// One chat line per entry in the text area. Blank lines are dropped: the server
/// carries no empty message, and keeping one would burn a turn in the rotation.
/// Lines are capped at `Bot::say`'s own 200-byte ceiling so a pasted paragraph
/// cannot become a send that is refused every time it comes around.
std::vector<std::string> splitChatLines(const std::string& text) {
    constexpr size_t kMaxLine = 200;
    std::vector<std::string> lines;
    size_t start = 0;
    while (start <= text.size()) {
        const size_t end = text.find('\n', start);
        std::string line =
            text.substr(start, end == std::string::npos ? std::string::npos : end - start);
        // A CRLF paste leaves a '\r' that would otherwise be sent as part of the
        // message.
        while (!line.empty() && (line.back() == '\r' || line.back() == ' ')) {
            line.pop_back();
        }
        if (line.size() > kMaxLine) {
            line.resize(kMaxLine);
        }
        if (!line.empty()) {
            lines.push_back(std::move(line));
        }
        if (end == std::string::npos) {
            break;
        }
        start = end + 1;
    }
    return lines;
}

/// Use one row when the labels fit. On narrow panes, wrap the tabs with the
/// same leading edge so every destination stays reachable.
int drawTabRow(const char* id, const char* const* glyphs, const char* const* labels, int count,
               int active, float height) {
    if (count <= 0) {
        return -1;
    }
    const ImGuiStyle& style = ImGui::GetStyle();
    const float spacing = space(1);
    const float avail = std::max(1.0f, ImGui::GetContentRegionAvail().x);
    const float horizontalPadding = style.FramePadding.x * 2.0f;
    const float totalSpacing = spacing * (count - 1);
    float iconTotal = totalSpacing;
    float labelTotal = totalSpacing;
    for (int i = 0; i < count; ++i) {
        const char* label = glyphs != nullptr && glyphs[i] != nullptr
                                ? icon::label(glyphs[i], labels[i]) : labels[i];
        const float labelWidth = ImGui::CalcTextSize(labels[i]).x + horizontalPadding;
        labelTotal += labelWidth;
        iconTotal += ImGui::CalcTextSize(label).x + horizontalPadding;
    }
    const bool showIcons = glyphs != nullptr && avail >= iconTotal;
    const bool singleRow = showIcons || avail >= labelTotal;
    const float spareWidth = singleRow ? (avail - (showIcons ? iconTotal : labelTotal)) / count
                                       : 0.0f;
    const auto tabText = [&](int index) {
        return showIcons && glyphs[index] != nullptr ? icon::label(glyphs[index], labels[index])
                                                     : labels[index];
    };
    const auto tabWidth = [&](int index) {
        return std::min(avail, ImGui::CalcTextSize(tabText(index)).x + horizontalPadding + spareWidth);
    };
    const auto startsLine = [&](float used, float width) {
        return used == 0.0f || (!singleRow && used + spacing + width > avail);
    };
    int rows = 0;
    float used = 0.0f;
    for (int i = 0; i < count; ++i) {
        const float width = tabWidth(i);
        if (startsLine(used, width)) {
            ++rows;
            used = width;
        } else {
            used += spacing + width;
        }
    }

    const bool compactAutomationTabs = id != nullptr && std::strcmp(id, "##botdetail_autotabs") == 0;
    const float rowHeight = compactAutomationTabs ? height + space(2) : height;
    ImGui::PushStyleVar(ImGuiStyleVar_ItemSpacing, ImVec2(spacing, spacing));
    ImGui::PushStyleVar(ImGuiStyleVar_FramePadding,
                        compactAutomationTabs
                            ? ImVec2(ImGui::GetStyle().FramePadding.x + space(3),
                                     ImGui::GetStyle().FramePadding.y)
                            : ImGui::GetStyle().FramePadding);
    ImGui::PushStyleVar(ImGuiStyleVar_FrameRounding,
                        compactAutomationTabs ? space(2) : ImGui::GetStyle().FrameRounding);
    const bool visible = ImGui::BeginChild(id, ImVec2(0.0f, rows * rowHeight + (rows - 1) * spacing),
                                            ImGuiChildFlags_None, ImGuiWindowFlags_NoScrollbar |
                                                ImGuiWindowFlags_NoBackground);
    int clicked = -1;
    if (visible) {
        used = 0.0f;
        for (int i = 0; i < count; ++i) {
            const float width = tabWidth(i);
            if (startsLine(used, width)) {
                used = width;
            } else {
                ImGui::SameLine();
                used += spacing + width;
            }
            const std::string label = std::string(tabText(i)) + "###" + labels[i];
            if (compactAutomationTabs) {
                if (navigationTab(label.c_str(), ImVec2(width, rowHeight), active == i)) clicked = i;
            } else if (navigationTab(label.c_str(), ImVec2(width, height), active == i)) {
                clicked = i;
            }
        }
    }
    ImGui::EndChild();
    ImGui::PopStyleVar(2);
    ImGui::PopStyleVar();
    return clicked;
}

} // namespace

void BotDetailPanel::focusLogs(int logTab) {
    tab_ = kLogsTabIndex;
    logTab_ = std::clamp(logTab, 0, kTrafficLogs);
}

void BotDetailPanel::draw(PanelContext& context, bool embedded) {
    core::AppContext& app = *context.app;
    zephyr::bot::Bot* bot = app.bots != nullptr ? app.bots->find(context.selectedBotId) : nullptr;

    if (!embedded) beginPanelPage("botdetail");
    if (bot == nullptr) {
        emptyState("No bot selected");
        if (!embedded) endPanelPage();
        return;
    }

    const auto snapshot = bot->snapshot();
    const auto hold = loginHoldLabel(snapshot);
    const std::string state = hold.empty() ? zephyr::bot::toString(snapshot.state) : hold;
    const float stateWidth = ImGui::CalcTextSize(state.c_str()).x;
    const float width = ImGui::GetContentRegionAvail().x;
    const float start = ImGui::GetCursorPosX();
    const bool inlineState = width >= stateWidth + space(24);
    {
        TextStyleScope heading(TextStyle::H2);
        textEllipsized(botDisplayName(snapshot, context.hideJammerBotNames),
                       inlineState ? width - stateWidth - space(3) : width);
    }
    if (inlineState) ImGui::SameLine(start + width - stateWidth);
    coloredText(state, hold.empty() ? botStateKind(snapshot.state) : loginHoldKind(snapshot),
                !inlineState);

    const char* tabLabels[] = {"Main", "World", "Inventory", "Players", "Automation", "Rotation", "Logs"};
    const char* tabIcons[] = {icon::Bots, icon::World, icon::Layers, icon::UserGroup,
                              icon::Settings, icon::Refresh, icon::New};
    const int clickedTab = drawTabRow("##botdetailtabs", tabIcons, tabLabels, IM_ARRAYSIZE(tabLabels), tab_,
                                      ImGui::GetFrameHeight());
    if (clickedTab >= 0) tab_ = clickedTab;
    ImGui::Separator();

    ImGuiWindowFlags contentFlags = ImGuiWindowFlags_None;
    if (tab_ == 0 || tab_ == kAutomationTabIndex) {
        contentFlags = ImGuiWindowFlags_NoScrollbar | ImGuiWindowFlags_NoScrollWithMouse;
    }
    if (ImGui::BeginChild("##botdetail_content", ImVec2(0.0f, 0.0f), ImGuiChildFlags_None,
                          contentFlags)) {
        switch (tab_) {
            case 0: drawOverview(*bot, snapshot, context); break;
            case 1: drawWorld(*bot, context); break;
            case 2: drawInventory(*bot, context); break;
            case 3: drawPlayers(*bot); break;
            case kAutomationTabIndex: drawAutomation(*bot, context); break;
            case 5: drawRotation(*bot, context); break;
            case kLogsTabIndex: drawLogs(*bot, context); break;
        }
    }
    ImGui::EndChild();

    if (!embedded) endPanelPage();
}

void BotDetailPanel::drawWorld(zephyr::bot::Bot& bot, PanelContext& context) {
    static const char* const tabs[] = {"Worldview", "Controls", "Scan"};
    const int picked = drawTabRow("##world_tabs", nullptr, tabs, IM_ARRAYSIZE(tabs), worldTab_,
                                  ImGui::GetFrameHeight());
    if (picked >= 0) {
        worldTab_ = picked;
        ImGui::SetWindowFocus();
    }

    // The scan is per bot: it reads the world *this* bot has loaded, so two bots
    // in different worlds get two different scans. It used to be a Tools page
    // keyed off the selected bot, which made "the selected bot" a hidden input.
    if (worldTab_ == 2) {
        growScan_.draw(context, /*embedded=*/true);
        return;
    }

    if (!bot.hasWorld()) {
        if (bot.state() == bot::BotState::Connected || bot.state() == bot::BotState::EnteringWorld) {
            worldSelectMenu(bot, worldMenuName_, worldMenuStatus_);
        } else {
            emptyState("Not in a world");
        }
        controlsWrench_.drawWrenchDialog(context, &bot);
        return;
    }
    if (context.atlas == nullptr) {
        emptyState("Sprite cache unavailable");
        return;
    }
    if (worldTab_ == 1) {
        drawWorldControls(bot, context);
        return;
    }
    const game::World& world = bot.world().world();
    // The weather the world blob names. It is what decides the sky the canvas
    // paints behind the tiles, so it is stated rather than implied, and an id
    // above the client's enum still prints as "weather 91".
    const uint16_t weather =
        world.currentWeather() != 0 ? world.currentWeather() : world.baseWeather();
    {
        static std::string worldFilter_;
        static int worldChip_ = 1;
        searchInput("##world_filter", worldFilter_, "Filter");
        ImGui::SameLine();
        static const char* kChips[] = {"Top", "My", "Recent"};
        for (int i = 0; i < 3; ++i) {
            const bool active = worldChip_ == i;
            if (active) {
                ImGui::PushStyleColor(ImGuiCol_Button,
                                      ImVec4(palette().accent.x, palette().accent.y,
                                             palette().accent.z, 0.9f));
                ImGui::PushStyleColor(ImGuiCol_ButtonHovered,
                                      ImVec4(palette().accent.x, palette().accent.y,
                                             palette().accent.z, 0.9f));
                ImGui::PushStyleColor(ImGuiCol_Text, ImVec4(0.05f, 0.05f, 0.06f, 1.0f));
            }
            if (ImGui::SmallButton(kChips[i])) worldChip_ = i;
            if (active) ImGui::PopStyleColor(3);
            ImGui::SameLine();
        }
        (void)weather;
    }
    if (ImGui::BeginChild("##botdetail_worldinfo", ImVec2(0.0f, 24.0f), ImGuiChildFlags_None,
                          ImGuiWindowFlags_NoScrollbar)) {
        icon::text(icon::World, world.name().c_str());
        ImGui::SameLine();
        ImGui::TextDisabled("%dx%d", world.width(), world.height());
    }
    ImGui::EndChild();

    // Leave the current world and stay connected: same verb as the header band,
    // placed here so the Worldview subtab can do it without switching tabs.
    if (actionButton(icon::SignOut, "Leave world", true,
                     "Leave the current world and stay connected")) {
        const auto left = bot.leaveWorld();
        if (!left.isOk()) {
            coloredText(left.error().toString(), StatusKind::Warning, true);
        }
    }

    if (context.app != nullptr) {
        ImGui::SameLine();
        if (ImGui::Checkbox("Simplified world rendering", &context.performanceMode)) {
            persistBool(*context.app, "appearance.performance_mode", context.performanceMode);
        }
    }

    auto& view = context.worldCanvas;
    const auto generation = bot.worldGeneration();
    if (worldPreviewBotId_ != bot.id() || worldPreviewGeneration_ != generation) {
        worldPreviewBotId_ = bot.id();
        worldPreviewGeneration_ = generation;
        view.zoomFactor = 1.0f;
        view.panX = 0.0f;
        view.panY = 0.0f;
        view.lastViewInputAt = -1.0;
    }

    if (cookingPickerBot_ != bot.id() || cookingPickerWorld_ != generation) cookingPickerBot_ = 0;
    bool picking = cookingPickerBot_ == bot.id() && !bot.automation()->hasTaskNamed(bot::AutoCookTask::kName);
    if (picking && ImGui::Button("Done selecting ovens")) {
        cookingPickerBot_ = 0;
        tab_ = kAutomationTabIndex;
        picking = false;
    }
    const auto plan = bot.configSnapshot().cooking;
    const auto task = cookingTasks_.find(bot.id());
    const auto progress = task != cookingTasks_.end() ? task->second->progress() : bot::AutoCookTask::Progress{};
    view.tileMarkers.clear();
    if (plan.world == world.name() && bot.items() != nullptr) {
        const auto guard = world.readGuard();
        const auto colors = palette();
        using OvenState = bot::AutoCookTask::OvenProgress::State;
        for (const auto& position : plan.ovens) {
            const auto [x, y] = position;
            const auto* tile = world.tile(x, y);
            if (tile == nullptr || !game::cooking::isSupportedOven(*tile, *bot.items())) continue;
            const auto entry = std::ranges::find(progress.ovens, position, &bot::AutoCookTask::OvenProgress::position);
            const auto state = entry != progress.ovens.end() ? entry->state : OvenState::Waiting;
            const auto color = state == OvenState::Preparing ? colors.accent
                : state == OvenState::Cooking ? colors.warning
                : state == OvenState::Completed ? colors.success
                : state == OvenState::Failed ? colors.error : colors.textSecondary;
            auto& marker = view.tileMarkers.emplace_back(WorldCanvasState::TileMarker{
                x, y, ImGui::GetColorU32(color), {}, 0.0f});
            if (!progress.finished && state == OvenState::Cooking) {
                marker.label = std::to_string((entry->remainingMs + 999) / 1000) + "s";
                marker.progress = entry->fraction;
            }
        }
    }
    view.allowClick = picking;
    view.allowPan = picking;
    view.allowZoom = true;
    view.resetViewAfterIdleSeconds = 3.0;
    view.fillWidth = false;
    view.minTilePixels = 0.0f;
    view.gameLook = true;
    view.showGrid = false;
    view.dropScale = 0.52f;
    WorldCanvas canvas;
    canvas.draw(bot, view, *context.atlas, 2, context.performanceMode);
    view.tileMarkers.clear();
    if (!picking || view.clickedX < 0 || bot.items() == nullptr ||
        bot.worldGeneration() != generation) return;

    const auto selectedOven = std::pair{view.clickedX, view.clickedY};
    {
        const auto guard = world.readGuard();
        const auto* tile = world.tile(selectedOven.first, selectedOven.second);
        if (tile == nullptr || !game::cooking::isSupportedOven(*tile, *bot.items())) return;
    }
    auto config = bot.configSnapshot();
    if (!toggleCookingOven(config.cooking, world.name(), selectedOven)) return;
    bot.updateConfig(config);
    if (context.app != nullptr && context.app->bots != nullptr)
        static_cast<void>(context.app->bots->save());
}

void BotDetailPanel::drawWorldControls(zephyr::bot::Bot& bot, PanelContext& context) {
    auto& hotbar = worldHotbars_[bot.id()];
    const bool botChanged = worldControlBotId_ != bot.id();
    if (botChanged) {
        breakHeldSince_ = -1.0;
        worldControlBotId_ = bot.id();
        worldControlStatus_.clear();
    }

    auto& view = controlsCanvas_;
    view.allowZoom = true;
    view.followPlayer = true;
    view.minTilePixels = 32.0f;
    view.minZoomTilePixels = 20.0f;
    view.gameLook = true;
    view.showMissingIds = false;
    view.dropScale = 0.52f;
    const auto& world = bot.world().world();
    ImGui::TextUnformatted(world.name().c_str());
    ImGui::SameLine();
    if (ImGui::SmallButton("-##world_zoom")) view.zoomFactor /= kZoomStep;
    if (ImGui::IsItemHovered()) ImGui::SetTooltip("Zoom out");
    ImGui::SameLine();
    if (ImGui::SmallButton("+##world_zoom")) view.zoomFactor *= kZoomStep;
    if (ImGui::IsItemHovered()) ImGui::SetTooltip("Zoom in");
    ImGui::SameLine();
    if (breakHeldSince_ >= 0.0 && ImGui::IsMouseDown(ImGuiMouseButton_Left) &&
        ImGui::GetTime() - breakHeldSince_ > 4.0) {
        coloredText("Holding break may lead to a ban.", StatusKind::Warning, true);
    } else if (worldControlStatus_.empty()) {
        ImGui::TextDisabled("A / D to move, W to jump");
    } else {
        textEllipsizedCurrent(worldControlStatus_);
    }

    constexpr ImGuiPopupFlags anyPopup = ImGuiPopupFlags_AnyPopupId | ImGuiPopupFlags_AnyPopupLevel;
    const bool keyboard = ImGui::IsWindowFocused(ImGuiFocusedFlags_ChildWindows) &&
                          !ImGui::GetIO().WantTextInput && !ImGui::IsPopupOpen(nullptr, anyPopup);
    constexpr ImGuiKey slotKeys[] = {ImGuiKey_1, ImGuiKey_2, ImGuiKey_3, ImGuiKey_4};
    if (keyboard) {
        for (int i = 0; i < IM_ARRAYSIZE(slotKeys); ++i) {
            if (ImGui::IsKeyPressed(slotKeys[i], false)) hotbar.activeSlot = i;
        }
    }
    view.showWrenches = hotbar.activeSlot == 1;

    const float gap = ImGui::GetStyle().ItemSpacing.x;
    const float width = ImGui::GetContentRegionAvail().x;
    const float buttonSize = std::clamp((width - 6.0f * gap) / 7.0f, 22.0f, 54.0f);
    const float canvasHeight = std::max(1.0f, ImGui::GetContentRegionAvail().y - buttonSize -
                                               ImGui::GetStyle().ItemSpacing.y);
    view.clickedX = -1;
    view.clickedWrenchNetId = 0;
    view.holdingTile = false;
    if (ImGui::BeginChild("##controls_map", ImVec2(0.0f, canvasHeight), ImGuiChildFlags_None,
                          ImGuiWindowFlags_NoScrollbar | ImGuiWindowFlags_NoScrollWithMouse)) {
        WorldCanvas canvas;
        canvas.draw(bot, view, *context.atlas, 2, context.performanceMode);
    }
    ImGui::EndChild();

    const ImVec2 square(buttonSize, buttonSize);
    const ImVec2 rowStart = ImGui::GetCursorPos();
    const auto direction = [&](const char* id, ImGuiDir arrow, const char* hint, ImGuiKey key) {
        ImGui::PushStyleVar(ImGuiStyleVar_FrameRounding, buttonSize * 0.5f);
        ImGui::ArrowButtonEx(id, arrow, square);
        ImGui::PopStyleVar();
        const bool held = ImGui::IsItemActive() && ImGui::IsMouseDown(ImGuiMouseButton_Left);
        if (ImGui::IsItemHovered()) ImGui::SetTooltip("%s", hint);
        return held || (keyboard && ImGui::IsKeyDown(key));
    };
    const bool left = direction("##world_left", ImGuiDir_Left, "Left (A)", ImGuiKey_A);
    ImGui::SameLine();
    const bool right = direction("##world_right", ImGuiDir_Right, "Right (D)", ImGuiKey_D);
    ImGui::SameLine();

    const float hotbarWidth = 4.0f * buttonSize + 3.0f * gap;
    ImGui::SetCursorPosX(std::max(ImGui::GetCursorPosX(), rowStart.x + (width - hotbarWidth) * 0.5f));
    const auto* catalogue = bot.items();
    for (int slot = 0; slot < 4; ++slot) {
        ImGui::PushID(slot);
        const bool blockSlot = slot >= 2;
        constexpr uint16_t kFistSprite = protocol::actionId::kFistItemId;
        const uint16_t itemId = blockSlot ? hotbar.blocks[slot - 2]
                                         : (slot == 0 ? kFistSprite : protocol::actionId::kWrenchItemId);
        const uint32_t count = blockSlot && itemId != 0 ? bot.inventory().countOf(itemId) : 0;
        const auto* item = catalogue != nullptr && itemId != 0 ? catalogue->find(itemId) : nullptr;
        const char* tool = slot == 0 ? "Fist" : "Wrench";
        const std::string label = !blockSlot ? tool : (item != nullptr ? item->name : "Choose block");
        const bool active = hotbar.activeSlot == slot;
        ImGui::PushStyleColor(ImGuiCol_Button, IM_COL32(24, 47, 59, 255));
        ImGui::PushStyleColor(ImGuiCol_ButtonHovered, IM_COL32(39, 72, 88, 255));
        ImGui::PushStyleColor(ImGuiCol_ButtonActive, IM_COL32(52, 88, 103, 255));
        if (ImGui::Button("##slot", square)) {
            hotbar.activeSlot = slot;
            if (blockSlot && count == 0) ImGui::OpenPopup("##slot_blocks");
        }
        ImGui::PopStyleColor(3);
        const bool hovered = ImGui::IsItemHovered();
        if (blockSlot) ImGui::OpenPopupOnItemClick("##slot_blocks");
        auto* draw = ImGui::GetWindowDrawList();
        const ImVec2 min = ImGui::GetItemRectMin();
        const ImVec2 max = ImGui::GetItemRectMax();
        draw->AddRect(min, max, active ? IM_COL32(255, 209, 77, 255) : IM_COL32(105, 153, 177, 255),
                      5.0f, active ? 2.0f : 1.0f);
        const bool matchesTool = blockSlot || (item != nullptr && item->actionType ==
                                 (slot == 0 ? game::itemType::kFist : game::itemType::kWrench));
        auto state = AtlasTextures::EntryState::Missing;
        const bool emptyBlockSlot = blockSlot && count == 0;
        const AtlasRef sprite = item != nullptr && matchesTool && !emptyBlockSlot
                                    ? context.atlas->acquireSprite(*item, state) : AtlasRef{};
        if (sprite.ready()) {
            const float inset = buttonSize * 0.20f;
            const auto& platform = ImGui::GetPlatformIO();
            if (platform.DrawCallback_SetSamplerNearest) {
                draw->AddCallback(platform.DrawCallback_SetSamplerNearest);
            }
            draw->AddImage(sprite.texture, ImVec2(min.x + inset, min.y + inset),
                           ImVec2(max.x - inset, max.y - inset));
            if (platform.DrawCallback_SetSamplerLinear) {
                draw->AddCallback(platform.DrawCallback_SetSamplerLinear);
            }
        } else {
            const std::string fallback = blockSlot ? (emptyBlockSlot ? "+" : std::to_string(itemId))
                                                   : (slot == 0 ? "Fist" : icon::Wrench);
            const ImVec2 size = ImGui::CalcTextSize(fallback.c_str());
            draw->PushClipRect(min, max, true);
            draw->AddText(ImVec2(min.x + (buttonSize - size.x) * 0.5f,
                                 min.y + (buttonSize - size.y) * 0.5f),
                          IM_COL32_WHITE, fallback.c_str());
            draw->PopClipRect();
        }
        const char number[] = {static_cast<char>('1' + slot), '\0'};
        draw->AddText(ImVec2(min.x + 4.0f, min.y + 2.0f), IM_COL32(205, 226, 237, 255), number);
        if (blockSlot && count > 0) {
            const std::string amount = std::to_string(count);
            const ImVec2 size = ImGui::CalcTextSize(amount.c_str());
            draw->AddText(ImVec2(max.x - size.x - 4.0f, max.y - size.y - 2.0f),
                          IM_COL32_WHITE, amount.c_str());
        }
        if (hovered) {
            if (emptyBlockSlot) {
                ImGui::SetTooltip("Choose a block from the backpack");
            } else {
                ImGui::SetTooltip(blockSlot ? "%s\nRight-click to change block" : "%s", label.c_str());
            }
        }
        if (blockSlot && ImGui::BeginPopup("##slot_blocks", ImGuiWindowFlags_NoMove)) {
            if (itemId != 0 && ImGui::Selectable("Clear slot")) hotbar.blocks[slot - 2] = 0;
            bool hasBlocks = false;
            if (catalogue != nullptr) {
                for (const auto& entry : bot.inventory().entries()) {
                    const auto* definition = catalogue->find(entry.id);
                    if (definition == nullptr || entry.count == 0) continue;
                    const auto type = definition->actionType;
                    if (type != game::itemType::kForegroundBlock &&
                        type != game::itemType::kBackgroundBlock &&
                        type != game::itemType::kDoor && type != game::itemType::kLock) continue;
                    hasBlocks = true;
                    const std::string choice = definition->name + "  x" + std::to_string(entry.count);
                    ImGui::PushID(entry.id);
                    if (ImGui::Selectable(choice.c_str(), entry.id == itemId)) {
                        hotbar.blocks[slot - 2] = entry.id;
                        hotbar.activeSlot = slot;
                    }
                    ImGui::PopID();
                }
            }
            if (!hasBlocks) ImGui::TextDisabled("No blocks in backpack");
            ImGui::EndPopup();
        }
        ImGui::PopID();
        ImGui::SameLine();
    }
    direction("##world_up", ImGuiDir_Up, "Jump (W)", ImGuiKey_W);
    const bool jump = ImGui::IsItemActivated() || (keyboard && ImGui::IsKeyPressed(ImGuiKey_W, false));

    const auto report = [&](const core::Status& status) {
        if (!zephyr::bot::pacedOut(status)) {
            worldControlStatus_ = status.isOk() ? "" : std::string(status.error().message());
        }
    };
    if (hotbar.activeSlot != 0 || !view.holdingTile) {
        breakHeldSince_ = -1.0;
    }
    if (view.clickedWrenchNetId > 0) {
        report(controlsWrench_.requestPlayerWrench(bot, view.clickedWrenchNetId));
    } else if (hotbar.activeSlot == 0 && (view.clickedX >= 0 || view.holdingTile)) {
        const int x = view.clickedX >= 0 ? view.clickedX : view.hoverX;
        const int y = view.clickedX >= 0 ? view.clickedY : view.hoverY;
        bool occupied = false;
        {
            const auto guard = world.readGuard();
            if (const auto* tile = world.tile(x, y)) {
                occupied = tile->foreground != 0 || tile->background != 0;
            }
        }
        if (occupied) {
            const auto status = bot.punch(x, y, false);
            report(status);
            if (status.isOk() && breakHeldSince_ < 0.0) {
                breakHeldSince_ = ImGui::GetTime();
            }
        }
    } else if (view.clickedX >= 0) {
        if (hotbar.activeSlot == 1) {
            report(controlsWrench_.requestWrench(bot, view.clickedX, view.clickedY, false));
        } else {
            const uint16_t itemId = hotbar.blocks[hotbar.activeSlot - 2];
            if (itemId == 0 || !bot.inventory().has(itemId)) {
                worldControlStatus_ = "Choose a block from the backpack";
            } else {
                report(bot.place(view.clickedX, view.clickedY, itemId, false));
            }
        }
    }
    const bool popup = ImGui::IsPopupOpen(nullptr, anyPopup);
    const int dx = popup ? 0 : static_cast<int>(right) - static_cast<int>(left);
    const double now = ImGui::GetTime();
    if (bot.walking()) {
        manualVerticalSpeed_ = 0.0f;
        manualJumpPending_ = false;
        manualMoveAt_ = now;
        if (dx != 0 || (!popup && jump)) {
            bot.stopWalk();
        } else {
            controlsWrench_.drawWrenchDialog(context, &bot);
            return;
        }
    }
    const int32_t netId = bot.localPlayerNetId();
    if (manualWorld_ != world.name() || manualNetId_ != netId ||
        now - manualMoveAt_ > 0.25 || botChanged) {
        manualWorld_ = world.name();
        manualNetId_ = netId;
        manualVerticalSpeed_ = 0.0f;
        manualJumpPending_ = false;
        manualMoveAt_ = now;
    }
    manualJumpPending_ |= !popup && jump;
    constexpr double kStepSeconds = 1.0 / 30.0;
    if (now - manualMoveAt_ >= kStepSeconds) {
        const float dt = static_cast<float>(std::min(now - manualMoveAt_, 0.05));
        manualMoveAt_ = now;
        if (const auto* player = bot.localPlayer()) {
            constexpr float kTile = 32.0f;
            constexpr float kEdge = 0.25f;
            // Standing packets use tile Y + 2. Test collisions at the feet.
            constexpr float kFeetOffset = game::kPlayerFeetOffsetPixels - kEdge;
            constexpr float kWalkSpeed = 150.0f;
            const float reportedGravity = bot.characterGravity();
            const float reportedJump = bot.characterJumpSpeed();
            const float gravity = std::isfinite(reportedGravity) && reportedGravity > 0.0f
                                      ? reportedGravity : 250.0f;
            const float jumpSpeed = std::isfinite(reportedJump) && reportedJump > 0.0f
                                      ? std::min(reportedJump, 600.0f) : 200.0f;
            const float oldX = player->worldX;
            const float oldY = player->worldY + kFeetOffset;
            int x = player->x;
            const int y = static_cast<int>(std::floor(oldY / kTile));
            const int facing = dx != 0 ? (dx < 0 ? 1 : 0) : player->direction;
            float nextX = oldX + static_cast<float>(dx) * kWalkSpeed * dt;
            float nextY = oldY;
            bool grounded = false;
            {
                const auto guard = world.readGuard();
                const int targetX = static_cast<int>(std::floor(nextX / kTile));
                if (targetX != x && !world.canTraverse(x, y, targetX, y)) {
                    nextX = dx > 0 ? (x + 1) * kTile - kEdge : x * kTile;
                } else {
                    x = targetX;
                }
                const float floorY = (y + 1) * kTile - kEdge;
                const bool support = !world.canTraverse(x, y, x, y + 1);
                grounded = support && oldY >= floorY - 0.05f && manualVerticalSpeed_ >= 0.0f;
                if (grounded && manualJumpPending_) {
                    manualVerticalSpeed_ = -jumpSpeed;
                    grounded = false;
                }
                if (!grounded) {
                    const float previousSpeed = manualVerticalSpeed_;
                    manualVerticalSpeed_ = std::min(previousSpeed + gravity * dt, 450.0f);
                    nextY += (previousSpeed + manualVerticalSpeed_) * 0.5f * dt;
                    if (nextY < kFeetOffset) {
                        nextY = kFeetOffset;
                        manualVerticalSpeed_ = 0.0f;
                    }
                    const int targetY = static_cast<int>(std::floor(nextY / kTile));
                    const int vertical = (targetY > y) - (targetY < y);
                    for (int row = y; row != targetY; row += vertical) {
                        if (!world.canTraverse(x, row, x, row + vertical)) {
                            grounded = vertical > 0;
                            nextY = grounded ? (row + 1) * kTile - kEdge : row * kTile;
                            manualVerticalSpeed_ = 0.0f;
                            break;
                        }
                    }
                }
            }
            if (nextX != oldX || nextY != oldY) {
                const auto state = !grounded ? game::PlayerState::Jumping
                                            : dx != 0 ? game::PlayerState::Walking : game::PlayerState::Idle;
                const auto status = bot.moveManual(nextX, nextY - kFeetOffset, facing, state);
                if (!status.isOk()) {
                    manualVerticalSpeed_ = 0.0f;
                    report(status);
                }
            }
        }
        manualJumpPending_ = false;
    }
    controlsWrench_.drawWrenchDialog(context, &bot);
}

void BotDetailPanel::drawOverview(zephyr::bot::Bot& bot, const zephyr::bot::BotSnapshot& snapshot,
                                  PanelContext& context) {
    // The sanctioned door, not Bot's own start/stop: BotManager routes through
    // the login gate and its own bookkeeping.
    zephyr::bot::BotManager* bots =
        context.app != nullptr && context.app->bots != nullptr ? context.app->bots.get() : nullptr;
    const bool online = zephyr::bot::isOnline(snapshot.state);
    // One report slot for every control on this tab. A paced-out action is not a
    // failure -- it sent nothing and lost nothing -- so it says "waiting".
    auto reportAction = [&](const core::Status& status, const char* okText) {
        if (status.isOk()) {
            actionStatus_ = okText != nullptr ? okText : std::string();
            actionStatusKind_ = StatusKind::Success;
        } else if (zephyr::bot::pacedOut(status)) {
            actionStatus_ = "Queued behind the pacer";
            actionStatusKind_ = StatusKind::Neutral;
        } else {
            actionStatus_ = status.error().message();
            actionStatusKind_ = StatusKind::Warning;
        }
    };
    const float spacing = ImGui::GetStyle().ItemSpacing.x;
    const float available = ImGui::GetContentRegionAvail().x;
    const bool twoColumns = available >= 520.0f;
    const float cardWidth = twoColumns ? (available - spacing) * 0.5f : 0.0f;
    // -- Bot Information -----------------------------------------------------
    //
    // Only facts that exist. There is deliberately no Level, account age,
    // hours-played or global online-count row: none of them is in a packet
    // Zephyr decodes (no `level` pipe, no accountAge, no population count), and
    // a fabricated number on a bot's page is worse than an absent one.
    const auto drawInformation = [&] {
        const std::string hold = loginHoldLabel(snapshot);
        propertyRow("status", hold.empty() ? zephyr::bot::toString(snapshot.state) : hold,
                    hold.empty() ? botStateKind(snapshot.state) : loginHoldKind(snapshot));
        // The malady replaces the activity word: a malady is a fact about the
        // account that lasts for minutes, and the activity is already on the
        // Session card. "-" when the account has none, never an invented word.
        propertyRow("malady", snapshot.maladyName.empty() ? "-" : snapshot.maladyName,
                    snapshot.maladyName.empty() ? StatusKind::Idle : StatusKind::Warning);
        propertyRow("user", snapshot.hiddenBySignalJammer
                                 ? botDisplayName(snapshot, context.hideJammerBotNames)
                                 : (snapshot.username.empty() ? "unknown" : snapshot.username));
        propertyRow("world",
                    !botHasWorld(snapshot)
                        ? botWorldLabel(snapshot)
                        : snapshot.worldName + " (" + std::to_string(snapshot.x) + ", " +
                              std::to_string(snapshot.y) + ")");
        propertyRow("players here", std::to_string(snapshot.playersInWorld));
        propertyRow("ping", snapshot.pingMs == 0 ? "not measured"
                                                 : std::to_string(snapshot.pingMs) + " ms",
                    pingKind(snapshot.pingMs, snapshot.maxPingMs));
        propertyRow("maximum ping", snapshot.maxPingMs == 0 ? "off"
                                                              : std::to_string(snapshot.maxPingMs) + " ms");
        propertyRow("online for", formatDuration(snapshot.uptimeMs));

        ImGui::Separator();

        const float buttonWidth = (ImGui::GetContentRegionAvail().x - spacing) * 0.5f;
        if (actionButton(icon::Run, "Connect", bots != nullptr && !online && !botIsBusy(snapshot.state),
                         nullptr, 0, buttonWidth, ButtonVariant::Primary)) {
            reportAction(startBotAsync(*context.app, bot.id()), nullptr);
        }
        ImGui::SameLine();
        if (actionButton(icon::Stop, "Disconnect", online, nullptr, 0, buttonWidth)) {
            reportAction(bot.stop(bot::DisconnectReason::UserRequest), nullptr);
        }

        ImGui::Spacing();

        const char* warpLabel = snapshot.state == bot::BotState::EnteringWorld ? "Warping..." : "Warp";
        const float warpWidth = ImGui::CalcTextSize(warpLabel).x + 2.0f * ImGui::GetStyle().FramePadding.x;
        const float inputWidth = std::max(1.0f, ImGui::GetContentRegionAvail().x - warpWidth - spacing);
        const bool submitted = textField("overview_world_name", warpWorld_, "World name",
                                         ImGuiInputTextFlags_EnterReturnsTrue, inputWidth);
        ImGui::SameLine();
        const bool canWarp = bots != nullptr &&
            (snapshot.state == bot::BotState::Connected || snapshot.state == bot::BotState::InWorld) &&
            warpWorld_.find_first_not_of(" \t") != std::string::npos;
        ImGui::BeginDisabled(!canWarp);
        const bool clicked = ImGui::Button(warpLabel, ImVec2(warpWidth, 0.0f));
        ImGui::EndDisabled();
        if (canWarp && (submitted || clicked)) {
            reportAction(bots->warp(bot.id(), warpWorld_, true), "Warp requested");
        }
    };
    const auto drawMovement = [&] {
        // -- Movement ------------------------------------------------------------
        //
        // One tile per press through Bot::moveTo, which rides the walk pacer.
        const char* kRespawn = "Respawn";
        const float respawnWidth =
            ImGui::CalcTextSize(kRespawn).x + ImGui::GetStyle().FramePadding.x * 2.0f;
        ImGui::SetCursorPosX(ImGui::GetCursorPosX() + ImGui::GetContentRegionAvail().x - respawnWidth);
        ImGui::BeginDisabled(!online);
        if (ImGui::Button(kRespawn)) {
            reportAction(bot.respawn(), "Respawn requested");
        }
        ImGui::EndDisabled();

        const ImVec2 kKey(40.0f, 28.0f);
        // Centred: a pad pinned to the left edge of a half-width card reads as a
        // control that failed to lay out rather than as a d-pad.
        const float padWidth = 3.0f * kKey.x + 2.0f * spacing;
        const float padIndent =
            std::max(0.0f, (ImGui::GetContentRegionAvail().x - padWidth) * 0.5f);
        ImGui::Indent(padIndent);
        if (ImGui::BeginTable("##dpad", 3, ImGuiTableFlags_SizingFixedFit)) {
            for (int col = 0; col < 3; ++col) {
                const std::string columnName = "##dpadcol" + std::to_string(col);
                ImGui::TableSetupColumn(columnName.c_str(), ImGuiTableColumnFlags_WidthFixed,
                                        kKey.x + 2.0f);
            }
            for (int row = 0; row < 3; ++row) {
                ImGui::TableNextRow();
                for (int col = 0; col < 3; ++col) {
                    ImGui::TableSetColumnIndex(col);
                    if ((row == 0 || row == 2) && col != 1) {
                        ImGui::Dummy(kKey);
                        continue;
                    }
                    const std::string id = "##pad" + std::to_string(row * 3 + col);
                    const bool leave = row == 1 && col == 1;
                    if (leave) ImGui::BeginDisabled(!bot.hasWorld());
                    const bool pressed = ImGui::Button(leave ? (std::string(icon::SignOut) + id).c_str()
                                                             : id.c_str(), kKey);
                    if (leave) setTooltip("Leave world");
                    if (leave) ImGui::EndDisabled();
                    if (!leave) {
                        const ImVec2 min = ImGui::GetItemRectMin();
                        const ImVec2 max = ImGui::GetItemRectMax();
                        const ImVec2 center((min.x + max.x) * 0.5f, (min.y + max.y) * 0.5f);
                        const ImU32 color = ImGui::GetColorU32(ImGuiCol_Text);
                        const float dx = static_cast<float>(col - 1);
                        const float dy = static_cast<float>(row - 1);
                        const ImVec2 tip(center.x + dx * 8, center.y + dy * 8);
                        const ImVec2 baseA(center.x - dy * 7, center.y + dx * 7);
                        const ImVec2 baseB(center.x + dy * 7, center.y - dx * 7);
                        const ImVec2 tail(center.x - dx * 7, center.y - dy * 7);
                        ImGui::GetWindowDrawList()->AddLine(center, tail, color, 3.0f);
                        ImGui::GetWindowDrawList()->AddTriangleFilled(tip, baseA, baseB, color);
                    }
                    if (pressed && leave) {
                        reportAction(bot.leaveWorld(), "Left world");
                    } else if (pressed) {
                        reportAction(bot.moveTo(snapshot.x + (col - 1), snapshot.y + (row - 1)),
                                     nullptr);
                    }
                }
            }
            ImGui::EndTable();
        }
        ImGui::Unindent(padIndent);
    };
    const auto drawFollow = [&] {
        auto config = bot.configSnapshot();
        if (chatOwnerBotId_ != bot.id()) {
            chatOwnerBotId_ = bot.id();
            chatOwnerText_ = config.chatOwner;
            followOwnerEditing_ = false;
            chatOwnerStatus_.clear();
        }

        bool followOwner = !config.chatOwner.empty() || followOwnerEditing_;
        ImGui::BeginDisabled(bots == nullptr);
        bool save = toggleSwitch("overview_follow_owner", "Follow Player", followOwner);
        if (followOwner) {
            save |= textField("overview_chat_owner", chatOwnerText_, "Player GrowID",
                              ImGuiInputTextFlags_EnterReturnsTrue, -1.0f);
            setTooltip("Press Enter to save.");
        }
        ImGui::EndDisabled();

        if (save && bots != nullptr) {
            config.chatOwner = followOwner ? chatOwnerText_ : std::string();
            followOwnerEditing_ = followOwner && config.chatOwner.empty();
            chatOwnerStatus_.clear();
            if (config.chatOwner != bot.config().chatOwner) {
                bot.updateConfig(config);
                const auto saved = bots->save();
                if (!saved.isOk()) chatOwnerStatus_ = saved.error().message();
            }
        }
        if (!chatOwnerStatus_.empty()) coloredText(chatOwnerStatus_, StatusKind::Warning);
    };

    // -- Preferences ---------------------------------------------------------
    //
    // Only what is truly a preference. "Auto accept", "auto disconnect on mod",
    // an anti-ban mode and the like have no backing feature in this app; a
    // switch that does nothing is the worst kind of dummy data.
    using SharedSwitch = zephyr::bot::BotManager::SharedSwitch;
    const auto applySwitchToAll = [&](SharedSwitch setting, bool value) {
        if (bots == nullptr) return;
        ImGui::PushID(static_cast<int>(setting));
        if (ImGui::SmallButton("Apply to all")) {
            const auto result = bots->setSwitchForAll(setting, value);
            notify(result.isOk() ? "Applied to all bots" : result.error().toString(),
                   result.isOk() ? StatusKind::Success : StatusKind::Error);
        }
        ImGui::PopID();
    };

    const auto drawPreferences = [&] {
        zephyr::bot::BotConfig config = bot.configSnapshot();
        bool changed = false;
        const float rowLeft = ImGui::GetCursorPosX();
        const float rowWidth = ImGui::GetContentRegionAvail().x;
        ImGui::AlignTextToFramePadding();
        ImGui::TextUnformatted("Auto Reconnect");
        ImGui::SameLine();
        const float switchWidth = 34.0f;
        const ImGuiStyle& style = ImGui::GetStyle();
        const float gearWidth = ImGui::CalcTextSize(icon::Settings).x + style.FramePadding.x * 2.0f;
        const float gearX = rowLeft + rowWidth - gearWidth - switchWidth - style.ItemSpacing.x;
        const auto remaining = bots != nullptr && config.autoReconnect
            ? bots->reconnectSecondsRemaining(bot.id()) : std::nullopt;
        const std::string delayLabel = !remaining && config.autoReconnectRandomDelay
            ? "15â€“25s" : std::to_string(remaining.value_or(config.autoReconnectDelaySeconds)) + "s";
        ImGui::SetCursorPosX(std::max(ImGui::GetCursorPosX(),
            gearX - style.ItemSpacing.x - ImGui::CalcTextSize(delayLabel.c_str()).x));
        ImGui::TextUnformatted(delayLabel.c_str());
        ImGui::SameLine();
        if (ImGui::SmallButton(icon::label(icon::Settings, "##auto_reconnect_gear"))) {
            ImGui::OpenPopup("##reconnect_delay");
        }
        setTooltip("Set the delay before reconnecting this bot");
        ImGui::SameLine();
        changed |= toggleSwitch("pref_auto_reconnect", "", config.autoReconnect, switchWidth);
        if (ImGui::BeginPopup("##reconnect_delay", ImGuiWindowFlags_NoMove)) {
            ImGui::TextUnformatted("Reconnect delay");
            int mode = config.autoReconnectRandomDelay ? 1 : 0;
            const char* modes[] = {"Fixed", "Random 15â€“25 s"};
            ImGui::SetNextItemWidth(190.0f);
            if (ImGui::Combo("Mode##reconnect_delay_mode", &mode, modes, IM_ARRAYSIZE(modes))) {
                config.autoReconnectRandomDelay = mode == 1;
                changed = true;
            }
            ImGui::BeginDisabled(config.autoReconnectRandomDelay);
            int seconds = static_cast<int>(config.autoReconnectDelaySeconds);
            ImGui::SetNextItemWidth(190.0f);
            if (ImGui::InputInt("Seconds##reconnect_delay_seconds", &seconds, 1, 10)) {
                config.autoReconnectDelaySeconds = static_cast<uint32_t>(std::clamp(seconds, 5, 300));
                changed = true;
            }
            ImGui::EndDisabled();
            changed |= textField("reconnect_world", config.autoReconnectWorld,
                                 "WORLD|DOOR ID (optional)", 0, 190.0f);
            setTooltip("Join this destination after an automatic reconnect; leave empty to stay at the world menu.");
            ImGui::Separator();
            applySwitchToAll(SharedSwitch::AutoReconnect, config.autoReconnect);
            ImGui::EndPopup();
        }
        changed |= toggleSwitch("pref_start_paused", "Start Paused", config.startPaused);
        // Maximum ping, shaped like Auto Reconnect above: the switch is the
        // feature, the gear the number. An InputInt on its own had no way to
        // say "off" except typing 0, which read as a limit of zero.
        ImGui::AlignTextToFramePadding();
        ImGui::TextUnformatted("Maximum Ping");
        ImGui::SameLine();
        const std::string pingLabel = config.maxPingMs == 0 ? "off"
                                                            : std::to_string(config.maxPingMs) + " ms";
        ImGui::SetCursorPosX(std::max(ImGui::GetCursorPosX(),
            gearX - style.ItemSpacing.x - ImGui::CalcTextSize(pingLabel.c_str()).x));
        ImGui::TextUnformatted(pingLabel.c_str());
        ImGui::SameLine();
        ImGui::BeginDisabled(config.maxPingMs == 0);
        if (ImGui::SmallButton(icon::label(icon::Settings, "##max_ping_gear"))) {
            ImGui::OpenPopup("##max_ping");
        }
        setTooltip("Set the ping limit");
        ImGui::EndDisabled();
        ImGui::SameLine();
        // No separate "enabled" key: a non-zero limit IS the switch, so the
        // number and the flag can never disagree. Turning it on seeds 500 ms
        // rather than 0, which is a limit that would kick every bot.
        bool maxPingOn = config.maxPingMs != 0;
        if (toggleSwitch("pref_max_ping", "", maxPingOn, switchWidth)) {
            config.maxPingMs = maxPingOn ? std::max<uint32_t>(config.maxPingMs, 100) : 0;
            changed = true;
        }
        if (ImGui::BeginPopup("##max_ping", ImGuiWindowFlags_NoMove)) {
            ImGui::TextUnformatted("Ping limit");
            int pingLimit = static_cast<int>(config.maxPingMs == 0 ? 500 : config.maxPingMs);
            ImGui::SetNextItemWidth(190.0f);
            if (ImGui::InputInt("Milliseconds##max_ping_ms", &pingLimit, 50, 250)) {
                config.maxPingMs = static_cast<uint32_t>(std::clamp(pingLimit, 50, 60000));
                changed = true;
            }
            ImGui::EndPopup();
        }
        // Moderator safety. The switch is Lucifer's "Auto Disconnect On Mod".
        // The threshold lives beside it, not behind a gear: the gear sat next to
        // a label whose meaning changed with the number, and it was the only
        // control on the card that looked like a button but was a menu.
        ImGui::AlignTextToFramePadding();
        ImGui::TextUnformatted(config.autoDisconnectModThreshold > 0
                                   ? "Auto Disconnect on Mod" : "Leave on Moderator");
        ImGui::SameLine();
        ImGui::SetCursorPosX(std::max(ImGui::GetCursorPosX(),
            rowLeft + rowWidth - switchWidth - ImGui::GetStyle().ItemSpacing.x));
        changed |= toggleSwitch("pref_leave_on_mod", "", config.autoLeaveOnMod, switchWidth);
        setTooltip("Leaves the world when a moderator spawns. The threshold below "
                   "escalates to a full disconnect.");
        if (config.autoLeaveOnMod) {
            int threshold = static_cast<int>(config.autoDisconnectModThreshold);
            ImGui::SetNextItemWidth(120.0f);
            if (ImGui::InputInt("Mods before disconnect##mod_disconnect_threshold", &threshold, 1, 1)) {
                config.autoDisconnectModThreshold =
                    static_cast<uint32_t>(std::clamp(threshold, 0, 64));
                changed = true;
            }
            setTooltip("0 = leave the world only.");
        }
        changed |= toggleSwitch("pref_auto_tutorial", "Auto Tutorial", config.autoTutorial);
        changed |= toggleSwitch("pref_auto_accept_lock", "Auto-accept lock access",
                                config.autoAcceptLockAccess);
        changed |= toggleSwitch("pref_auto_enter_portal", "Auto-enter portals",
                                config.autoEnterPortal);
        setTooltip("Skips the main exit.");
        ImGui::AlignTextToFramePadding();
        ImGui::TextUnformatted("Auto Buy Pack");
        ImGui::SameLine();
        ImGui::SetCursorPosX(std::max(ImGui::GetCursorPosX(), gearX));
        if (ImGui::SmallButton(icon::label(icon::Settings, "##auto_buy_pack_gear"))) {
            autoBuyGemsDraft_ = config.autoBuyPack.gemsLimit;
            autoBuyStorageDraft_ = config.autoBuyPack.storageWorld;
            ImGui::OpenPopup("##auto_buy_pack");
        }
        ImGui::SameLine();
        changed |= toggleSwitch("pref_auto_buy_pack", "", config.autoBuyPack.enabled, switchWidth);
        if (ImGui::BeginPopup("##auto_buy_pack", ImGuiWindowFlags_NoMove)) {
            using Settings = zephyr::bot::BotConfig::AutoBuyPackSettings;
            ImGui::TextUnformatted("Auto Buy Pack");
            ImGui::SetNextItemWidth(200.0f);
            if (ImGui::BeginCombo("Pack", "World Lock Ã—2")) {
                if (ImGui::Selectable("World Lock Ã—2", true)) ImGui::CloseCurrentPopup();
                ImGui::EndCombo();
            }
            ImGui::SetNextItemWidth(200.0f);
            ImGui::InputInt("Gems limit", &autoBuyGemsDraft_, 1000, 10000);
            textField("auto_buy_storage_world", autoBuyStorageDraft_, "Storage world", 0, 200.0f);

            const bool validGems = autoBuyGemsDraft_ >= Settings::kMinimumGems;
            const bool validWorld = Settings::validStorageWorld(autoBuyStorageDraft_);
            if (!validGems) mutedText("Minimum 4,000 gems for 2 World Locks.");
            ImGui::BeginDisabled(!validGems || !validWorld || bots == nullptr);
            if (ImGui::Button("Apply")) {
                config.autoBuyPack.gemsLimit = autoBuyGemsDraft_;
                config.autoBuyPack.storageWorld = autoBuyStorageDraft_;
                changed = true;
                ImGui::CloseCurrentPopup();
            }
            ImGui::EndDisabled();
            ImGui::EndPopup();
        }
        if (changed && bots != nullptr) {
            // One door for a config change, then persist: updateConfig writes the
            // durable copy the next save() serializes, and clears a permanent
            // login stop so a corrected setting can actually be tried.
            bot.updateConfig(config);
            static_cast<void>(bots->save());
        }
    };

    // -- AutoCollect Settings ------------------------------------------------
    //
    // Same source as the Farm tab card: BotConfig::autoFarm + collectRangeTiles.
    // Edits here write the same config the farm/collect tasks read, so the two
    // cards can never diverge. Range is capped 1..5 (Bot::setCollectRangeTiles).
    const auto drawCollect = [&] {
        if (collectBotId_ != bot.id()) {
            collectBotId_ = bot.id();
            collectBlacklistText_.clear();
            for (const uint16_t id : bot.config().autoFarm.itemBlacklist) {
                if (!collectBlacklistText_.empty()) collectBlacklistText_ += ", ";
                collectBlacklistText_ += std::to_string(id);
            }
        }

        zephyr::bot::BotConfig::AutoFarmSettings settings = bot.config().autoFarm;
        bool settingsChanged = false;
        const auto drawCollectionSwitch = [&](const char* id, const char* label, bool& value,
                                               SharedSwitch setting) {
            const ImGuiStyle& style = ImGui::GetStyle();
            const float applyWidth = ImGui::CalcTextSize("Apply to all").x +
                                     2.0f * style.FramePadding.x + style.ItemSpacing.x;
            const float width = ImGui::GetContentRegionAvail().x;
            const bool inlineAction = bots != nullptr && width >= applyWidth + toggleSwitchWidth(label);
            settingsChanged |= toggleSwitch(id, label, value, inlineAction ? width - applyWidth : 0.0f);
            if (inlineAction) ImGui::SameLine();
            applySwitchToAll(setting, value);
        };
        drawCollectionSwitch("overview_autocollect", "Auto Collect", settings.autoCollect,
                             SharedSwitch::AutoCollect);
        if (ImGui::CollapsingHeader("Collection options")) {
            drawCollectionSwitch("overview_ignore_gems", "Ignore Gems", settings.ignoreGems,
                                 SharedSwitch::IgnoreGems);
            drawCollectionSwitch("overview_ignore_essences", "Ignore Essences", settings.ignoreEssences,
                                 SharedSwitch::IgnoreEssences);
            int range = bot.collectRangeTiles();
            ImGui::SetNextItemWidth(120.0f);
            if (ImGui::InputInt("Range (tiles)", &range, 1, 1,
                                ImGuiInputTextFlags_CharsDecimal)) {
                const int clamped = std::clamp(range, 1, bot::BotConfig::kMaxCollectRangeTiles);
                if (clamped != bot.collectRangeTiles()) {
                    bot.setCollectRangeTiles(clamped);
                    if (context.app != nullptr && context.app->bots != nullptr) {
                        static_cast<void>(context.app->bots->save());
                    }
                }
            }
            setTooltip("Same range as Automation > Farm.");
            if (textField("overview_collect_blacklist", collectBlacklistText_, "Ignored item IDs, e.g. 2, 3")) {
                std::vector<uint16_t> blacklist;
                std::stringstream input(collectBlacklistText_);
                std::string token;
                bool valid = true;
                while (std::getline(input, token, ',')) {
                    const size_t first = token.find_first_not_of(" \t\r\n");
                    const size_t last = token.find_last_not_of(" \t\r\n");
                    const std::string trimmed = first == std::string::npos
                                                    ? std::string()
                                                    : token.substr(first, last - first + 1);
                    int id = 0;
                    const auto parsed = std::from_chars(trimmed.data(), trimmed.data() + trimmed.size(), id);
                    if (trimmed.empty() || parsed.ec != std::errc{} ||
                        parsed.ptr != trimmed.data() + trimmed.size() || id <= 0 || id > 65535) {
                        valid = false;
                        break;
                    }
                    blacklist.push_back(static_cast<uint16_t>(id));
                }
                if (valid) {
                    settings.itemBlacklist = std::move(blacklist);
                    settingsChanged = true;
                }
            }
        }
        if (settingsChanged) {
            bot.setAutoFarmSettings(settings);
            if (context.app != nullptr && context.app->bots != nullptr) {
                static_cast<void>(context.app->bots->save());
            }
        }

    };

    const auto drawPacing = [&] {
        // int copies, not int& onto the uint32_t fields: an int& bound to a
        // uint32_t through a cast is a strict-aliasing violation, and ImGui
        // writes a signed int into it.
        const zephyr::bot::ActionPacer::Settings current = bot.pacer().settings();
        int walkMs = static_cast<int>(current.walkMs);
        int tileMs = static_cast<int>(current.tileMs);
        int chatMs = static_cast<int>(current.chatMs);
        int inventoryMs = static_cast<int>(current.inventoryMs);
        int warpMs = static_cast<int>(current.warpMs);
        int jitterMs = static_cast<int>(current.jitterMs);
        bool changed = false;
        bool committed = false;
        const auto delayControl = [&](const char* id, const char* label, int& value, int maximum,
                                      const char* help, int minimum = 0) {
            ImGui::PushID(id);
            const ImGuiStyle& style = ImGui::GetStyle();
            const float right = ImGui::GetCursorPosX() + ImGui::GetContentRegionAvail().x;
            ImGui::TextUnformatted(label);
            const std::string formatted = formatDelay(static_cast<uint64_t>(std::max(0, value)));
            ImGui::SameLine();
            ImGui::SetCursorPosX(std::max(ImGui::GetCursorPosX(), right - ImGui::CalcTextSize(formatted.c_str()).x));
            mutedText(formatted);
            ImGui::SetNextItemWidth(-1.0f);
            ImGui::PushStyleVar(ImGuiStyleVar_FramePadding, ImVec2(style.FramePadding.x, 2.0f));
            changed |= ImGui::SliderInt("##delay", &value, minimum, maximum, "", ImGuiSliderFlags_AlwaysClamp);
            ImGui::PopStyleVar();
            committed |= ImGui::IsItemDeactivatedAfterEdit();
            if (ImGui::IsItemHovered()) ImGui::SetTooltip("%s\nCtrl+click to enter milliseconds.", help);
            ImGui::PopID();
            ImGui::Spacing();
        };

        // One clock per row, stacked. The two-column table packed three sliders
        // into the width of a card and made the label row wrap on a narrow
        // window; each delay reads as a block now, the order the pacer uses.
        delayControl("walk_ms", "Walk", walkMs, 3000, "Delay between steps.");
        delayControl("tile_ms", "Tile actions", tileMs, 2000, "Punch, place, collect, cast and reel.");
        delayControl("chat_ms", "Chat", chatMs, 5000, "Delay between chat lines.");
        delayControl("inventory_ms", "Inventory", inventoryMs, 2000, "Drop, trash and wear.");
        delayControl("warp_ms", "Warp", warpMs, 30000, "Delay between world joins.");

        ImGui::Separator();
        bool dynamicDelay = current.jitterMs > 0;
        if (toggleSwitch("pacing_jitter", "Random delay", dynamicDelay)) {
            jitterMs = dynamicDelay ? 250 : 0;
            changed = true;
            committed = true;
        }
        if (dynamicDelay) {
            delayControl("jitter_ms", "Maximum extra delay", jitterMs, 2000,
                         "Adds a random delay between zero and this amount.", 1);
        }

        if (changed) {
            zephyr::bot::ActionPacer::Settings pacing = current;
            pacing.walkMs = static_cast<uint32_t>(walkMs);
            pacing.tileMs = static_cast<uint32_t>(tileMs);
            pacing.chatMs = static_cast<uint32_t>(chatMs);
            pacing.inventoryMs = static_cast<uint32_t>(inventoryMs);
            pacing.warpMs = static_cast<uint32_t>(warpMs);
            pacing.jitterMs = static_cast<uint32_t>(jitterMs);
            // One door: this also updates config_.pacing, which is what a save()
            // serializes. Editing the pacer alone left the durable copy at the
            // startup numbers, so walk ms reverted on the next launch.
            bot.setPacing(pacing);
        }
        if (committed && context.app != nullptr && context.app->bots != nullptr) {
            // A drag changes the value on every frame; save only when an edit
            // actually ended, or dragging one slider rewrites bots.json
            // dozens of times.
            static_cast<void>(context.app->bots->save());
        }

        ImGui::Separator();
        // One line, not three property rows: these three are the pacer's health
        // and are read together, and a row each turns a summary into a table.
        mutedText("Allowed " + std::to_string(bot.pacer().allowed()) + " Â· refused " +
                  std::to_string(bot.pacer().refused()) + " Â· last delay " +
                  formatDelay(static_cast<uint64_t>(bot.pacer().lastDelayMs())), true);
    };

    const auto drawStatus = [&] {
        if (!actionStatus_.empty()) coloredText(actionStatus_, actionStatusKind_);
        if (!snapshot.lastError.empty()) coloredText(snapshot.lastError, StatusKind::Error);
    };
    const auto drawPanel = [](const char* id, const std::string& title, float width, float height,
                              const auto& drawBody) {
        if (beginCard(id, title, width, height)) {
            if (ImGui::BeginChild("##body", ImVec2(0.0f, 0.0f))) drawBody();
            ImGui::EndChild();
        }
        endCard();
    };
    const auto information = [&] {
        drawInformation();
        drawStatus();
    };
    const auto movement = [&] {
        drawMovement();
        ImGui::Separator();
        drawCollect();
    };
    const auto preferences = [&] {
        drawPreferences();
        ImGui::Separator();
        drawFollow();
    };

    const std::string informationTitle = icon::label(icon::Info, "Bot Information");
    const std::string movementTitle = icon::label(icon::Switch, "Movement");
    const std::string preferencesTitle = icon::label(icon::Settings, "Preferences");
    const std::string intervalsTitle = icon::label(icon::Clock, "Intervals");
    if (twoColumns) {
        const float height = ImGui::GetContentRegionAvail().y;
        const float topHeight = std::min(ImGui::GetFrameHeightWithSpacing() * 13.0f, height * 0.56f);
        drawPanel("##bot_information", informationTitle, cardWidth, topHeight, information);
        ImGui::SameLine();
        drawPanel("##bot_movement", movementTitle, 0.0f, topHeight, movement);

        drawPanel("##bot_preferences", preferencesTitle, cardWidth, 0.0f, preferences);
        ImGui::SameLine();
        drawPanel("##bot_intervals", intervalsTitle, 0.0f, 0.0f, drawPacing);
        return;
    }

    const char* sections[] = {"Bot", "Move", "Prefs", "Intervals"};
    const int clicked = sectionTabs("overview_narrow", overviewNarrowTab_, sections, IM_ARRAYSIZE(sections), true);
    if (clicked >= 0) overviewNarrowTab_ = clicked;
    switch (overviewNarrowTab_) {
        case 1: drawPanel("##bot_movement", movementTitle, 0.0f, 0.0f, movement); break;
        case 2: drawPanel("##bot_preferences", preferencesTitle, 0.0f, 0.0f, preferences); break;
        case 3: drawPanel("##bot_intervals", intervalsTitle, 0.0f, 0.0f, drawPacing); break;
        default: drawPanel("##bot_information", informationTitle, 0.0f, 0.0f, information); break;
    }
}

void BotDetailPanel::drawInventory(zephyr::bot::Bot& bot, PanelContext& context) {
    const bool online = zephyr::bot::isOnline(bot.state());
    const auto capacity = bot.serverInventoryCapacity();
    const zephyr::game::Inventory& inventory = bot.inventory();
    // One row per distinct item id, which is the only shape the wire supports:
    // the server sends a run of (id, amount) pairs with no slot numbers at all
    // (Mori keeps the same `HashMap<u16, InventoryItem>`). The old grid numbered
    // 200 slots and drew the slot index for every empty one, which is where the
    // wall of stray digits came from -- there is no "slot 137" in the protocol.
    std::vector<zephyr::game::Inventory::Entry> items;
    if (online && capacity != 0) {
        items = inventory.entries();
        std::erase_if(items, [](const auto& item) { return item.id == game::kGemItemId; });
        ImGui::Text("%zu item stack%s, %zu of %u slots used", items.size(),
                    items.size() == 1 ? "" : "s", inventory.usedSlots(),
                    static_cast<unsigned>(capacity));
        ImGui::Separator();
    }

    if (items.empty()) {
        // Three different facts used to read as one: not connected, the bag
        // never arrived, and the server said the bag is empty. The middle one is
        // the one a user actually hits, and the server sends the bag exactly
        // once per login (right after enter_game), so "wait for a world join"
        // was wrong on both counts. `inventoryReceived()` is the server's own
        // answer to "was I ever told".
        const zephyr::bot::BotSnapshot snapshot = bot.snapshot();
        if (!online) {
            emptyState("Bot is not connected");
        } else if (capacity == 0) {
            emptyState("Bag not received yet");
            // The on-demand form of the retail client's item-data refresh: it
            // belongs here, after the session exists, not in the login (a live
            // 2026-10-31 login that sent it lost the world-select menu).
            if (beginToolbarRow("inventory_request")) {
                if (actionButton(icon::Refresh, "Request bag", true,
                                 "Ask the server to resend the item data; it responds with the "
                                 "item database and the bag")) {
                    const core::Status status = bot.refreshItemData();
                    inventoryStatus_ = status.isOk() ? "asked the server for the bag"
                                                     : status.error().toString();
                    inventoryStatusKind_ =
                        status.isOk() ? StatusKind::Success : StatusKind::Warning;
                }
            }
            endToolbarRow();
        } else {
            emptyState("Bag is empty");
        }
        if (!snapshot.lastError.empty()) {
            coloredText(snapshot.lastError, StatusKind::Warning, true);
        }
        if (!inventoryStatus_.empty()) {
            coloredText(inventoryStatus_, inventoryStatusKind_);
        }
        return;
    }

    const auto* catalogue = bot.items();
    auto* atlas = context.atlas;
    if (atlas != nullptr) atlas->pump(2);

    DataTable table("##inventory",
                    {{"ID", 54.0f, false, true, false, false},
                     {"Item", 0.0f, true, true, false, false}},
                    ImGuiTableFlags_Borders | ImGuiTableFlags_RowBg | ImGuiTableFlags_ScrollY,
                    DataTable::ColumnLayout::Fixed, true);
    if (const int sortColumn = table.sortedColumn(); sortColumn >= 0) {
        const bool ascending = table.ascending();
        std::stable_sort(items.begin(), items.end(), [&](const auto& a, const auto& b) {
            if (sortColumn == 0 || catalogue == nullptr) return ascending ? a.id < b.id : a.id > b.id;
            const int compared = _stricmp(catalogue->nameOf(a.id).c_str(), catalogue->nameOf(b.id).c_str());
            return ascending ? compared < 0 : compared > 0;
        });
    }

    const ImGuiStyle& style = ImGui::GetStyle();
    const float rowHeight = ImGui::GetFrameHeight();
    const float rowPitch = rowHeight + 2.0f * style.CellPadding.y;
    const float headerHeight = ImGui::GetTextLineHeight() + 2.0f * style.CellPadding.y;
    const float footerHeight = ImGui::GetFrameHeightWithSpacing() +
                               2.0f * ImGui::GetTextLineHeightWithSpacing() + style.ItemSpacing.y;
    const float tableHeight = std::min(headerHeight + rowPitch * static_cast<float>(items.size()),
        std::max(headerHeight + rowPitch, ImGui::GetContentRegionAvail().y - footerHeight));
    if (table.begin(ImVec2(0.0f, tableHeight))) {
        const ImGuiPlatformIO& platform = ImGui::GetPlatformIO();
        ImGuiListClipper clipper;
        clipper.Begin(static_cast<int>(items.size()));
        while (clipper.Step()) {
            for (int i = clipper.DisplayStart; i < clipper.DisplayEnd; ++i) {
                const auto& entry = items[static_cast<size_t>(i)];
                ImGui::TableNextRow(ImGuiTableRowFlags_None, rowPitch);
                ImGui::AlignTextToFramePadding();
                table.textCell(0, std::to_string(entry.id), StatusKind::Idle);

                const float itemWidth = table.nextColumn(1);
                const ImVec2 origin = ImGui::GetCursorScreenPos();
                ImGui::PushID(static_cast<int>(entry.id));
                if (ImGui::Selectable("##inventory_item", entry.id == selectedItemId_,
                                      ImGuiSelectableFlags_None, ImVec2(itemWidth, rowHeight))) {
                    selectedItemId_ = entry.id;
                    inventoryStatus_.clear();
                }
                ImGui::PopID();

                const auto* item = catalogue != nullptr ? catalogue->find(entry.id) : nullptr;
                const std::string itemName = item != nullptr && !item->name.empty()
                    ? item->name : "Unknown item #" + std::to_string(entry.id);
                const std::string suffix = " x" + std::to_string(entry.count);
                const std::string full = itemName + suffix;
                const float spriteSize = std::min(rowHeight, itemWidth);
                const float textWidth = std::max(0.0f, itemWidth - 2.0f * (spriteSize + style.ItemInnerSpacing.x));
                const float suffixWidth = ImGui::CalcTextSize(suffix.c_str()).x;
                const std::string shown = textWidth >= suffixWidth
                    ? ellipsize(itemName, textWidth - suffixWidth) + suffix : ellipsize(full, textWidth);
                auto* draw = ImGui::GetWindowDrawList();
                const ImVec2 textSize = ImGui::CalcTextSize(shown.c_str());
                draw->AddText(ImVec2(origin.x + (itemWidth - textSize.x) * 0.5f,
                                     origin.y + (rowHeight - textSize.y) * 0.5f),
                              ImGui::GetColorU32(ImGuiCol_Text), shown.c_str());
                if (atlas != nullptr && item != nullptr && spriteSize > 0.0f) {
                    auto state = AtlasTextures::EntryState::Missing;
                    const auto sprite = atlas->acquireSprite(*item, state);
                    if (sprite.ready()) {
                        const float y = origin.y + (rowHeight - spriteSize) * 0.5f;
                        if (platform.DrawCallback_SetSamplerNearest) draw->AddCallback(platform.DrawCallback_SetSamplerNearest);
                        draw->AddImage(sprite.texture, ImVec2(origin.x, y),
                                       ImVec2(origin.x + spriteSize, y + spriteSize));
                        if (platform.DrawCallback_SetSamplerLinear) draw->AddCallback(platform.DrawCallback_SetSamplerLinear);
                    }
                }
                if (shown != full && ImGui::IsItemHovered()) setTooltip(full);
            }
        }
    }
    table.end();

    ImGui::Separator();
    // Find the selected id in the current list. A stack the server removed since
    // it was clicked is gone from the list, so this reports that rather than a
    // stale count.
    const auto selected = std::find_if(
        items.begin(), items.end(),
        [&](const zephyr::game::Inventory::Entry& e) { return e.id == selectedItemId_; });
    if (selected == items.end()) {
        // Buttons stay visible (disabled) so the row is discoverable; no
        // verb is called without a selection.
        const float spacing = ImGui::GetStyle().ItemSpacing.x;
        const float actionWidth = std::max(
            70.0f, (ImGui::GetContentRegionAvail().x - spacing * 2.0f) / 3.0f);
        if (beginToolbarRow("inventory_actions")) {
            ImGui::BeginDisabled(true);
            actionButton(icon::User, "Wear", false, "Select an item above to wear it", 0, actionWidth);
            ImGui::SameLine();
            actionButton(icon::SignOut, "Drop", false, "Select an item above to drop it",
                         0, actionWidth, ButtonVariant::Quiet);
            ImGui::SameLine();
            actionButton(icon::Delete, "Trash", false, "Select an item above to trash it",
                         0, actionWidth, ButtonVariant::Destructive);
            ImGui::EndDisabled();
        }
        endToolbarRow();
        mutedText("Select an item above to act on it");
        return;
    }
    const std::string name = bot.items() != nullptr ? bot.items()->nameOf(selected->id)
                                                    : std::string();
    propertyRow("item", (name.empty() ? "unknown item #" + std::to_string(selected->id) : name) +
                            " (#" + std::to_string(selected->id) + ')');

    // Wear / Drop / Trash. All three go through the bot's own verbs, so each is
    // paced on the inventory clock and reports the wire's answer rather than a
    // local guess. Wear is offered only for clothing; the server owns the slot
    // and the item's own clothing type only decides which local equipment slot
    // mirrors it.
    const zephyr::game::ItemDefinition* definition =
        bot.items() != nullptr ? bot.items()->find(selected->id) : nullptr;
    const bool wearable = definition != nullptr &&
                          (definition->actionType == zephyr::game::itemType::kClothing ||
                           definition->category == zephyr::game::ItemCategory::Clothing);
    const float spacing = ImGui::GetStyle().ItemSpacing.x;
    const float actionWidth = std::max(
        70.0f, (ImGui::GetContentRegionAvail().x - spacing * 2.0f) / 3.0f);
    int& quantity=inventoryQuantities_.try_emplace(bot.id(),200).first->second;
    ImGui::SetNextItemWidth(-1.0f);
    ImGui::SliderInt("##inventory_quantity",&quantity,1,200,"Drop / Trash: %d",ImGuiSliderFlags_AlwaysClamp | ImGuiSliderFlags_NoInput);
    const uint32_t actionCount=std::min(static_cast<uint32_t>(quantity),bot.inventory().countOf(selected->id));
    mutedText(("Selected amount: "+std::to_string(actionCount)+" of "+std::to_string(selected->count)+" in bag").c_str());
    const bool canDrop = actionCount>0 && bot.state() == zephyr::bot::BotState::InWorld &&
                         bot.hasWorld() && bot.localPlayer() != nullptr;
    const bool canTrash = actionCount>0 && (bot.state() == zephyr::bot::BotState::InWorld ||
                          bot.state() == zephyr::bot::BotState::Connected);
    if (beginToolbarRow("inventory_actions")) {
        ImGui::BeginDisabled(!wearable);
        if (actionButton(icon::User, "Wear", wearable,
                         wearable ? "Equip this item"
                                  : "This item has no wearable slot",
                         0, actionWidth)) {
            const size_t slot = definition != nullptr
                                    ? std::min<size_t>(definition->clothingType,
                                                       zephyr::game::kEquipmentSlots - 1)
                                    : 0;
            const core::Status status = bot.wear(selected->id, slot);
            inventoryStatus_ = status.isOk() ? "wearing " + name : status.error().toString();
            inventoryStatusKind_ = status.isOk() ? StatusKind::Success : StatusKind::Warning;
        }
        ImGui::EndDisabled();
        ImGui::SameLine();
        if (actionButton(icon::SignOut, "Drop", canDrop,
                         canDrop ? "Drop the slider amount, limited to current stock" : "Join a world to drop items",
                         0, actionWidth, ButtonVariant::Quiet)) {
            const auto status=bot.dropFromInventory(selected->id,static_cast<uint32_t>(quantity));
            inventoryStatus_=status.isOk()?"Drop requested: "+std::to_string(actionCount)+" x "+name:status.error().toString();
            inventoryStatusKind_=status.isOk()?StatusKind::Neutral:StatusKind::Warning;
        }
        ImGui::SameLine();
        if (actionButton(icon::Delete, "Trash", canTrash,
                         canTrash ? "Permanently trash the slider amount, limited to current stock" : "Connect the bot first",
                         0, actionWidth, ButtonVariant::Destructive)) {
            const auto status=bot.trash(selected->id,actionCount);
            inventoryStatus_=status.isOk()?"Trash requested: "+std::to_string(actionCount)+" x "+name:status.error().toString();
            inventoryStatusKind_=status.isOk()?StatusKind::Neutral:StatusKind::Warning;
        }
    }
    endToolbarRow();
    if (!inventoryStatus_.empty()) {
        coloredText(inventoryStatus_, inventoryStatusKind_);
    }
}

void BotDetailPanel::drawPlayers(zephyr::bot::Bot& bot) {
    searchInput("players_filter", playerFilter_, "Filter by name");
    ImGui::Separator();

    std::vector<const zephyr::game::Player*> players;
    for (const zephyr::game::Player* player : bot.players().snapshot()) {
        if (!playerFilter_.empty() && game::colorStripped(player->name).find(playerFilter_) == std::string::npos) {
            continue;
        }
        players.push_back(player);
    }
    if (players.empty()) {
        if (bot.players().snapshot().empty()) {
            emptyState("Nobody here");
        } else {
            emptyState("No player matches the filter");
        }
        return;
    }

    DataTable table("##players",
                    {{"ID", 60.0f, false, true, true, false},
                     {"Name", 0.0f, true, true, false, false},
                     {"X", 50.0f, false, true, true, false},
                     {"Y", 50.0f, false, true, true, false},
                     {"State", 100.0f, false, true, false, false},
                     {"Local", 60.0f, false, true, false, false}},
                    ImGuiTableFlags_Borders | ImGuiTableFlags_RowBg |
                        ImGuiTableFlags_SizingFixedFit);
    if (const int sortColumn = table.sortedColumn(); sortColumn >= 0) {
        const bool ascending = table.ascending();
        std::stable_sort(players.begin(), players.end(),
                         [&](const zephyr::game::Player* a,
                             const zephyr::game::Player* b) {
                             switch (sortColumn) {
                             case 0: return ascending ? a->netId < b->netId : a->netId > b->netId;
                             case 1: {
                                 const int compared = _stricmp(game::colorStripped(a->name).c_str(),
                                                               game::colorStripped(b->name).c_str());
                                 return ascending ? compared < 0 : compared > 0;
                             }
                             case 2: return ascending ? a->x < b->x : a->x > b->x;
                             case 3: return ascending ? a->y < b->y : a->y > b->y;
                             case 4: {
                                 const int compared = _stricmp(
                                     zephyr::game::toString(a->state),
                                     zephyr::game::toString(b->state));
                                 return ascending ? compared < 0 : compared > 0;
                             }
                             default:
                                 return ascending ? !a->isLocal && b->isLocal
                                                  : a->isLocal && !b->isLocal;
                             }
                         });
    }
    if (table.begin()) {
        for (const zephyr::game::Player* player : players) {
            ImGui::PushID(player->netId);
            if (table.nextRow()) {
                table.textCell(0, std::to_string(player->netId), StatusKind::Idle);
                const float width = table.nextColumn(1);
                growtopiaText(player->name, ImGui::GetColorU32(ImGuiCol_Text), width);
                table.numberCell(2, std::to_string(player->x));
                table.numberCell(3, std::to_string(player->y));
                table.textCell(4, zephyr::game::toString(player->state),
                               player->isLocal ? StatusKind::Success : StatusKind::Neutral);
                if (player->isLocal) {
                    static_cast<void>(table.nextColumn(5));
                    badge("local", StatusKind::Running);
                } else {
                    table.emptyCell(5, "-");
                }
            }
            ImGui::PopID();
        }
    }
    table.end();
}

void BotDetailPanel::drawAutomation(zephyr::bot::Bot& bot, PanelContext& context) {
    if (bot.automation() == nullptr) {
        mutedText("Automation is not available");
        return;
    }

    auto& manager = *bot.automation();
    const bool taskActive = !manager.idle();
    const std::string taskName = manager.currentTaskName();
    const zephyr::bot::TaskState taskState = manager.currentTaskState();
    const char* taskStateLabel = taskName.empty() ? "Idle" : zephyr::bot::toString(taskState);
    const StatusKind taskStateKind = taskName.empty() ? StatusKind::Idle
        : taskState == zephyr::bot::TaskState::Running ? StatusKind::Running
        : taskState == zephyr::bot::TaskState::Waiting ? StatusKind::Warning : StatusKind::Neutral;
    const float stopWidth = ImGui::CalcTextSize("Stop").x +
                            ImGui::GetStyle().FramePadding.x * 2.0f + space(2);
    const float infoWidth = std::max(1.0f, ImGui::GetContentRegionAvail().x -
                                           stopWidth - ImGui::GetStyle().ItemSpacing.x);
    ImGui::BeginGroup();
    if (!taskName.empty()) {
        const float badgeWidth = ImGui::CalcTextSize(taskStateLabel).x + space(6);
        textEllipsized(taskName, std::max(1.0f, infoWidth - badgeWidth));
        ImGui::SameLine();
    }
    badge(taskStateLabel, taskStateKind);
    ImGui::EndGroup();
    ImGui::SameLine(ImGui::GetCursorPosX() + ImGui::GetContentRegionAvail().x - stopWidth);
    if (actionButton(icon::Stop, "Stop", taskActive, "Cancel queued and running automation")) {
        manager.cancelAll();
    }
    ImGui::Separator();

    static const char* kAutoLabels[] = {"Farm", "Dirt Farm", "Spam", "Fish", "Plant",
                                       "Malady", "Factory", "Geiger", "Clear World", "Cook", "Crime", "Auto Surgery", "Ghost Hunt"};
    const auto drawMalady = [&bot, &context] {
        if (beginCard("active_malady", "")) {
            const std::string active = bot.activeMalady();
            if (!active.empty()) propertyRow("Active", active);
            auto config = bot.configSnapshot();
            auto& settings = config.malady;
            auto* automation = bot.automation();
            const bool running = automation->hasTaskNamed("auto-malady");
            const auto activityToggle = [&](int target, const char* id, const char* label) {
                bool enabled = running && settings.target == target;
                ImGui::BeginDisabled(!enabled && (running || !automation->idle() ||
                                                  !zephyr::bot::isOnline(bot.state())));
                if (toggleSwitch(id, label, enabled)) {
                    if (!enabled) {
                        static_cast<void>(automation->cancelTaskNamed("auto-malady"));
                    } else {
                        const auto prepared = zephyr::bot::MaladyTask::activitySettings(bot, target);
                        if (prepared.hasError()) notify(prepared.error().toString(), StatusKind::Warning);
                        else {
                            settings = prepared.value();
                            const auto result = automation->enqueue(std::make_shared<zephyr::bot::MaladyTask>(settings), 1);
                            if (!result.isOk()) notify(result.error().toString(), StatusKind::Error);
                            else {
                                bot.updateConfig(config);
                                if (context.app && context.app->bots) static_cast<void>(context.app->bots->save());
                            }
                        }
                    }
                }
                ImGui::EndDisabled();
            };
            activityToggle(3, "auto_grumbleteeth", "Auto Grumbleteeth");
            activityToggle(0, "auto_chicken_feet", "Auto Chicken Feet");
            ImGui::Separator();
            ImGui::BeginDisabled(running);
            sectionHeader("Target");
            ImGui::SetNextItemWidth(-1.0f);
            bool changed = ImGui::Combo("##malady_target", &settings.target, zephyr::bot::kMaladyTargets,
                                        IM_ARRAYSIZE(zephyr::bot::kMaladyTargets));
            changed |= textField("malady_world", settings.world, "Preset world", 0,
                                 ImGui::GetContentRegionAvail().x);
            if (settings.target == 1 || settings.target == 2) {
                changed |= ImGui::InputInt("Target X", &settings.x);
                changed |= ImGui::InputInt("Target Y", &settings.y);
            }
            ImGui::EndDisabled();
            if (changed) {
                bot.updateConfig(config);
                if (context.app != nullptr && context.app->bots != nullptr) {
                    static_cast<void>(context.app->bots->save());
                }
            }
            const bool supported = settings.target >= 0 &&
                                   settings.target < zephyr::bot::kAvailableMaladyTargets;
            if (!supported) mutedText("This activity is not available yet.");
            bool enable = running;
            ImGui::BeginDisabled(!running && (!supported || !automation->idle() ||
                                               !zephyr::bot::isOnline(bot.state())));
            if (toggleSwitch("enable_auto_malady", "Enable Auto Malady", enable)) {
                if (enable) {
                    static_cast<void>(automation->enqueue(std::make_shared<zephyr::bot::MaladyTask>(settings), 1));
                } else {
                    static_cast<void>(automation->cancelTaskNamed("auto-malady"));
                }
            }
            ImGui::EndDisabled();
        }
        endCard();
    };
    const auto drawSelected = [&] {
        switch (automationTab_) {
        case 1: drawDirtFarm(bot, context); break;
        case 2: drawChatSpam(bot, context); break;
        case 3: drawAutoFishing(bot, context); break;
        case 4: drawPlantHarvest(bot, context); break;
        case 5: drawMalady(); break;
        case 6: drawFactory(bot, context); break;
        case 7: drawAutoGeiger(bot, context); break;
        case 8: {
            if (beginCard("auto_clear_world")) {
                auto& automation = *bot.automation();
                auto& bots = *context.app->bots;
                const auto name = zephyr::bot::AutoClearWorldTask::kName;
                auto& options = clearWorldSetup_[bot.id()];
                auto& setup = options.setup;
                const bool teamRunning = worldTeamRunning(bots, options.team);
                const bool running = teamRunning || automation.hasTaskNamed(name);
                auto blocker = worldSetupBlocker(bot, setup);
                if (blocker.empty()) blocker = worldTeamBlocker(bots, options.team);
                if (automationToggle("enable_clear_world", running, blocker.empty() && automation.idle())) {
                    if (teamRunning) {
                        stopWorldTeam(bots, options.team);
                    } else {
                        const auto makeWork = [] { return std::make_shared<bot::AutoClearWorldTask>(); };
                        const auto result = running ? automation.cancelTaskNamed(name) :
                            startWorldTeam(bots, bot, options.team, setup, makeWork(), makeWork);
                        if (!result.isOk()) notify(result.error().toString(), StatusKind::Error);
                    }
                }
                if (!running && !blocker.empty()) mutedText(blocker, true);
                else if (!running && !automation.idle()) mutedText("Stop the active automation first.");
                drawWorldAutomationSettings(bots, bot, setup, options.team, running);
            }
            endCard();
            break;
        }
        case 9: drawCookingRecipes(bot, context); break;
        case 10: drawCrime(bot, context); break;
        case 11: drawLiveActivity(bot, context, bot::LiveDialogTask::Kind::Surgery); break;
        case 12: drawAutoGhost(bot, context); break;
        default: drawFarm(bot, context); break;
        }
    };
    const auto& style = ImGui::GetStyle();
    const float width = ImGui::GetContentRegionAvail().x;
    const float listWidth = std::clamp(width * 0.20f, space(25), space(33));
    if (width >= listWidth + space(75)) {
        if (ImGui::BeginChild("##automation_sections", ImVec2(listWidth, 0.0f),
                              ImGuiChildFlags_AlwaysUseWindowPadding)) {
            mutedText("Modules");
            constexpr int railOrder[] = {0, 9, 10, 11, 3, 7, 12, 4, 2, 5, 1, 8, 6};
            for (const int i : railOrder) {
                if (navigationTab(kAutoLabels[i],
                                  ImVec2(ImGui::GetContentRegionAvail().x, ImGui::GetFrameHeight()),
                                  automationTab_ == i)) {
                    automationTab_ = i;
                }
            }
        }
        ImGui::EndChild();
        ImGui::SameLine();
    } else {
        if (ImGui::BeginChild("##automation_compact_sections",
                              ImVec2(0.0f, ImGui::GetFrameHeight() + ImGui::GetStyle().ScrollbarSize),
                              ImGuiChildFlags_None, ImGuiWindowFlags_HorizontalScrollbar)) {
            constexpr int railOrder[] = {0, 9, 10, 11, 3, 7, 12, 4, 2, 5, 1, 8, 6};
            for (int index = 0; index < IM_ARRAYSIZE(railOrder); ++index) {
                if (index != 0) ImGui::SameLine();
                const int item = railOrder[index];
                if (navigationTab(kAutoLabels[item], ImVec2(0.0f, ImGui::GetFrameHeight()),
                                  automationTab_ == item)) {
                    automationTab_ = item;
                }
            }
        }
        ImGui::EndChild();
    }

    const float detailsWidth = ImGui::GetContentRegionAvail().x;
    ImGui::PushID(automationTab_);
    if (ImGui::BeginChild("##automation_details", ImVec2(detailsWidth, 0.0f),
                          ImGuiChildFlags_Borders | ImGuiChildFlags_AlwaysUseWindowPadding,
                          ImGuiWindowFlags_NoScrollbar | ImGuiWindowFlags_NoScrollWithMouse)) {
        sectionHeader(icon::label(icon::Layers, kAutoLabels[automationTab_]));
        const float bodyHeight = std::max(1.0f, ImGui::GetContentRegionAvail().y);
        if (ImGui::BeginChild("##auto_controls", ImVec2(0.0f, bodyHeight), ImGuiChildFlags_None)) {
            ImGui::PushStyleVar(ImGuiStyleVar_ItemSpacing, ImVec2(style.ItemSpacing.x, space(1)));
            drawSelected();
            ImGui::PopStyleVar();
        }
        ImGui::EndChild();
    }
    ImGui::EndChild();
    ImGui::PopID();
}

void BotDetailPanel::drawAutoGhost(zephyr::bot::Bot& bot, PanelContext& context) {
    if (const auto reason=zephyr::bot::AutomationManager::disabledReason(zephyr::bot::AutoGhostTask::kName); !reason.empty()) {
        if (beginCard("auto_ghost")) {
            coloredText("Temporarily disabled pending verification",StatusKind::Warning,true);
            mutedText(std::string(reason),true);
        }
        endCard();
        return;
    }
    if (beginCard("auto_ghost")) {
        auto settings=bot.configSnapshot().autoGhost;
        auto& tasks=*bot.automation();
        const bool active=tasks.hasTaskNamed(zephyr::bot::AutoGhostTask::kName);
        mutedText("Equip the Neutron Gun and Pack, lure a ghost by firing, then stand above an active jar placed on a solid block. Goggles are optional.",true);
        ImGui::BeginDisabled(active);
        bool edited=textField("ghost_world",settings.world,"Hunt world (blank = current world)");
        if (bot.hasWorld() && ImGui::Button("Use current world##ghost")) {settings.world=bot.world().name();edited=true;}
        edited|=textField("ghost_pickup_world",settings.pickupWorld,"Pickup world (WORLD|DOOR optional)");
        edited|=textField("ghost_storage_world",settings.storageWorld,"Storage world (WORLD|DOOR optional)");
        mutedText("Pickup restocks empty jars; storage deposits captured ghosts and jar seeds. Leave a world blank to disable that trip.",true);
        edited|=ImGui::InputInt("Target captures (0 = continuous)",&settings.targetCount);
        settings.targetCount=std::clamp(settings.targetCount,0,100000);
        edited|=ImGui::SliderInt("Consecutive misses",&settings.maxMisses,1,20);
        if (ImGui::TreeNode("Hunt timing")) {
            edited|=ImGui::SliderInt("Shot interval",&settings.shotIntervalMs,150,2000,"%d ms");
            edited|=ImGui::SliderInt("Search timeout",&settings.idleTimeoutSeconds,10,3600,"%d s");
            ImGui::TreePop();
        }
        ImGui::EndDisabled();
        if(edited) bot.setAutoGhostSettings(settings);
        const auto valid=zephyr::bot::AutoGhostTask::validate(settings);
        const bool ready=zephyr::bot::isOnline(bot.state()) && !bot.configSnapshot().startPaused && bot.inventoryReceived();
        const std::string hint=active?"Stop ghost hunting":!valid.isOk()?valid.error().toString():!ready?"Connect and resume the bot first":!tasks.idle()?"Stop other automation first":"Start hunting with the tools in inventory";
        if (automationToggle("enable_ghost",active,ready && tasks.idle() && valid.isOk(),hint.c_str())) {
            auto result=core::Status::ok();
            if(active) result=tasks.cancelTaskNamed(zephyr::bot::AutoGhostTask::kName);
            else {
                if(context.app && context.app->bots) result=context.app->bots->save();
                if(result.isOk()) result=tasks.enqueue(std::make_shared<zephyr::bot::AutoGhostTask>(settings),1);
            }
            if(!result.isOk()) notify(result.error().toString(),StatusKind::Error);
        }
        const auto state=bot.ghostHuntSnapshot();
        ImGui::Separator();
        propertyRow("Status",zephyr::bot::toString(state.phase));
        if(!state.detail.empty()) mutedText(state.detail.c_str(),true);
        if(state.target) propertyRow("Ghost NPC",std::to_string(*state.target));
        if(state.jarX>=0) propertyRow("Jar tile",std::to_string(state.jarX)+", "+std::to_string(state.jarY));
        propertyRow("Confirmed captures",std::to_string(state.captured));
        propertyRow("Jars placed",std::to_string(state.jarsUsed));
        propertyRow("Unconfirmed / missed",std::to_string(state.missed));
        propertyRow("Shots sent",std::to_string(state.shots));
        if(ImGui::CollapsingHeader("Hunting inventory",ImGuiTreeNodeFlags_DefaultOpen)) {
            for(const std::string_view name:{"Neutron Gun","Neutron Pack","Ghost Jar","Ghost-In-A-Jar","Ghost Jar Seed"}) {
                const auto* definition=bot.items()?bot.items()->find(name):nullptr;
                propertyRow(std::string(name),definition?std::to_string(bot.inventory().countOf(static_cast<uint16_t>(definition->id))):"Missing from item database");
            }
        }
        mutedText("Jar: 2 s activation, then 5 s capture. Seasonal ghosts and boss fights are excluded.",true);
    }
    endCard();
}

void BotDetailPanel::drawAutoGeiger(zephyr::bot::Bot& bot, PanelContext& context) {
    const bool visible = beginCard("auto_geiger");
    if (visible) {
        auto settings = bot.configSnapshot().autoGeiger;
        auto& tasks = *bot.automation();
        const bool active = tasks.hasTaskNamed(zephyr::bot::AutoGeigerTask::kName);

        if (const auto signal = bot.lastGeigerSignal()) {
            propertyRow("Last signal", std::string(zephyr::bot::toString(signal->area)) + " (" +
                        std::to_string(signal->x) + ", " + std::to_string(signal->y) + ")");
        }
        ImGui::BeginDisabled(active);
        const float width = ImGui::GetContentRegionAvail().x;
        const bool sideBySide = width >= space(96);
        const float columnWidth = sideBySide ? (width - ImGui::GetStyle().ItemSpacing.x) * 0.5f : 0.0f;
        bool edited = false;
        if (beginCard("geiger_detection", icon::label(icon::ViewError, "Search"), columnWidth)) {
            edited |= textField("hunt_world", settings.huntWorld, "Hunt world", 0, ImGui::GetContentRegionAvail().x);
            edited |= textField("pickup_world", settings.pickupWorld, "Pickup world (optional)", 0,
                                ImGui::GetContentRegionAvail().x);
            ImGui::TextUnformatted("Recharge");
            ImGui::SetNextItemWidth(-1.0f);
            edited |= ImGui::SliderInt("##geiger_recharge", &settings.rechargeMinutes, 1, 60, "%d min");
        }
        endCard();
        if (sideBySide) ImGui::SameLine();
        if (beginCard("geiger_rewards", icon::label(icon::World, "Loot storage"))) {
            edited |= textField("loot_world", settings.lootWorld, "Loot world (optional)", 0,
                                ImGui::GetContentRegionAvail().x);
            edited |= textField("loot_ids", settings.lootItemIds, "Item IDs, comma-separated", 0,
                                ImGui::GetContentRegionAvail().x);
        }
        endCard();
        ImGui::EndDisabled();
        if (edited) bot.setAutoGeigerSettings(settings);

        const auto valid = zephyr::bot::AutoGeigerTask::validate(settings);
        const bool ready = zephyr::bot::isOnline(bot.state()) && !bot.configSnapshot().startPaused;
        const bool available = tasks.idle();
        const std::string hint = active ? "Stop the search or recharge cycle"
            : !valid.isOk() ? valid.error().toString()
            : !ready ? "Connect and resume the bot first"
            : !available ? "Stop other automation first"
            : "Save settings and start searching in a clear world";
        if (automationToggle("enable_geiger", active, ready && available && valid.isOk(), hint.c_str())) {
            core::Status result = core::Status::ok();
            if (active) {
                result = tasks.cancelTaskNamed(zephyr::bot::AutoGeigerTask::kName);
            } else {
                if (context.app != nullptr && context.app->bots != nullptr) {
                    result = context.app->bots->save();
                }
                if (result.isOk()) {
                    result = tasks.enqueue(std::make_shared<zephyr::bot::AutoGeigerTask>(settings), 1);
                }
            }
            if (!result.isOk()) notify(result.error().toString(), StatusKind::Error);
        }
        if (active) {
            propertyRow("Status", tasks.currentTaskName() == zephyr::bot::AutoGeigerTask::kName
                                      ? "Active" : "Queued");
        }
        if (const auto& fleet = bot.fleet(); fleet && ImGui::CollapsingHeader("Fleet results")) {
            const auto totals = fleet->geigerTotals();
            propertyRow("Fleet finds this run", std::to_string(totals.finds));
            if (!totals.items.empty() && ImGui::TreeNode("Fleet loot")) {
                std::vector<std::pair<uint16_t, uint64_t>> sorted(totals.items.begin(), totals.items.end());
                std::ranges::sort(sorted);
                for (const auto& [id, count] : sorted) {
                    const std::string name = bot.items() != nullptr ? bot.items()->nameOf(id) : "";
                    propertyRow(name.empty() ? "Item #" + std::to_string(id) : name, std::to_string(count));
                }
                ImGui::TreePop();
            }
        }
    }
    endCard();
}

void BotDetailPanel::drawFactory(zephyr::bot::Bot& bot, PanelContext& context) {
    if (beginCard("factory_setup", "")) {
        auto config = bot.configSnapshot();
        auto& plan = config.factory;
        auto* automation = bot.automation();
        const bool running = automation->hasTaskNamed("factory");
        bool changed = false;
        mutedText("Factory repeats: harvest a Dirt row, process the crop, replant, then store surplus. Wheat uses a Food Grinder; other supported blocks use PnB.", true);
        ImGui::BeginDisabled(running);
        ImGui::TextUnformatted("1. Choose the crop and farm world");
        changed |= textField("factory_world", plan.world, "Farm world");
        if (bot.hasWorld() && ImGui::Button("Use current world##factory")) { plan.world = bot.world().name(); changed = true; }
        const auto* seedItem = bot.items() ? bot.items()->find(plan.seed) : nullptr;
        if (ImGui::BeginCombo("Seed from inventory", seedItem ? seedItem->name.c_str() : "Choose a seed")) {
            if (bot.items()) for (const auto& item : bot.inventory().entries()) {
                const auto* definition = bot.items()->find(item.id);
                if (!definition || !definition->isSeedItem()) continue;
                ImGui::PushID(item.id);
                if (ImGui::Selectable((definition->name + " x" + std::to_string(item.count)).c_str(), plan.seed == item.id)) {
                    plan.seed = item.id; changed = true;
                }
                ImGui::PopID();
            }
            ImGui::EndCombo();
        }
        const auto input = [&](const char* label, int32_t& value) {
            if (ImGui::InputInt(label, &value)) {
                value = std::clamp(value, 0, 65535);
                changed = true;
            }
        };
        int32_t seed = plan.seed;
        input("Seed ID", seed);
        plan.seed = static_cast<uint16_t>(seed);
        ImGui::Separator();
        ImGui::TextUnformatted("2. Select one horizontal row of Dirt");
        mutedText("Coordinates are tiles. Floor Y is the Dirt below the seeds; planting happens at Floor Y - 1.", true);
        const auto* player = bot.localPlayer();
        ImGui::BeginDisabled(player == nullptr);
        if (ImGui::Button("Row starts at bot") && player) {
            plan.left = player->x; plan.right = std::max(plan.left, plan.right);
            plan.floorY = player->y + 1; changed = true;
        }
        ImGui::SameLine();
        if (ImGui::Button("Row ends at bot") && player) {
            if (player->y != plan.floorY - 1 || player->x < plan.left)
                notify("Stand on the same row, at or to the right of its start", StatusKind::Warning);
            else { plan.right = player->x; changed = true; }
        }
        ImGui::EndDisabled();
        input("Row left X", plan.left);
        input("Row right X", plan.right);
        input("Dirt floor Y", plan.floorY);
        ImGui::Separator();
        ImGui::TextUnformatted("3. Select the processing tile");
        const auto* crop = bot.items() != nullptr && plan.seed != 0 ? bot.items()->find(plan.seed - 1) : nullptr;
        if (crop != nullptr && crop->name == "Wheat") {
            mutedText("Enter the coordinates of an existing Food Grinder in the farm world.", true);
            input("Grinder X", plan.grinderX);
            input("Grinder Y", plan.grinderY);
        } else {
            mutedText("Choose an empty tile outside the planting row. The bot must be able to walk beside it.", true);
            ImGui::BeginDisabled(player == nullptr);
            if (ImGui::Button("PnB on tile right of bot") && player) {
                plan.breakX = player->x + 1; plan.breakY = player->y; changed = true;
            }
            ImGui::EndDisabled();
            input("PnB X", plan.breakX);
            input("PnB Y", plan.breakY);
        }
        ImGui::Separator();
        ImGui::TextUnformatted("4. Choose storage for surplus seeds and Flour");
        changed |= textField("factory_storage", plan.storage, "Storage world or WORLD|DOORID");
        mutedText("Drop X/Y is where the bot stands in Storage. Keep it away from the farm collection area.", true);
        ImGui::BeginDisabled(player == nullptr);
        if (ImGui::Button("Use bot position for storage") && player) {
            plan.storage = bot.world().name(); plan.dropX = player->x; plan.dropY = player->y; changed = true;
        }
        ImGui::EndDisabled();
        input("Drop X", plan.dropX);
        input("Drop Y", plan.dropY);
        int32_t threshold = static_cast<int32_t>(plan.threshold);
        if (ImGui::SliderInt("Store at", &threshold, 180, 200, "%d seeds")) {
            plan.threshold = static_cast<uint32_t>(threshold);
            changed = true;
        }
        ImGui::EndDisabled();
        if (changed) {
            bot.updateConfig(config);
            if (context.app != nullptr && context.app->bots != nullptr) {
                const auto saved = context.app->bots->save();
                if (!saved.isOk()) notify(saved.error().toString(), StatusKind::Error);
            }
        }
        const auto ready = zephyr::bot::FactoryTask(plan).validate(bot);
        if (!running && !ready.isOk()) coloredText(std::string(ready.error().message()), StatusKind::Warning, true);
        if (plan.right >= plan.left && plan.left >= 0) {
            const auto reserve = static_cast<uint32_t>(plan.right - plan.left + 1);
            propertyRow("Row length / seeds kept", std::to_string(reserve));
            propertyRow("Seeds in inventory", bot.inventoryReceived() ? std::to_string(bot.inventory().countOf(plan.seed)) : "Waiting for inventory");
            mutedText("Keep enough seeds or harvestable trees for the row. Start with a short row to verify your setup.", true);
        }
        if (automationToggle("enable_factory", running, ready.isOk() && zephyr::bot::isOnline(bot.state()) && automation->idle())) {
            const auto result = running ? automation->cancelTaskNamed("factory")
                : automation->enqueue(std::make_shared<zephyr::bot::FactoryTask>(plan), 1);
            if (!result.isOk()) notify(result.error().toString(), StatusKind::Error);
        }
    }
    endCard();
}

void BotDetailPanel::drawRotation(zephyr::bot::Bot& bot, PanelContext& context) {
    if (rotationBotId_ != bot.id()) {
        const auto saved = bot.configSnapshot();
        rotationBotId_ = bot.id();
        rotationFarms_.clear();
        for (const std::string& world : saved.rotationWorlds) {
            if (!rotationFarms_.empty()) rotationFarms_ += '\n';
            rotationFarms_ += world;
        }
        rotationHome_ = saved.rotationHomeWorld;
        rotationStorage_ = saved.rotationSeedStorageWorld;
        rotationBlockId_ = saved.rotationBlockId;
        rotationSeedId_ = saved.rotationSeedId;
        rotationFarmSeconds_ = static_cast<int>(saved.rotationFarmSeconds);
        rotationHomeSeconds_ = static_cast<int>(saved.rotationHomeSeconds);
        rotationSeedDropAmount_ = static_cast<int>(saved.rotationSeedDropAmount);
        rotationSeedThreshold_ = static_cast<int>(saved.rotationSeedStorageThreshold);
        rotationRestSeconds_ = static_cast<int>(saved.rotationRestSeconds);
        rotationGemLimit_ = static_cast<int>(saved.rotationGemLimit);
        rotationStatus_.clear();
    }
    static const char* const labels[] = {"Bot", "Farm", "Storage"};
    const int picked = drawTabRow("##rotation_tabs", nullptr, labels, IM_ARRAYSIZE(labels),
                                  rotationTab_, ImGui::GetFrameHeight());
    if (picked >= 0) rotationTab_ = picked;

    auto config = bot.configSnapshot();
    auto* automation = bot.automation();
    const bool enabled = automation->hasTaskNamed("farm rotation");
    bool edited = false;
    const auto save = [&] {
        config.rotationWorlds.clear();
        std::istringstream worlds(rotationFarms_);
        std::string line;
        while (std::getline(worlds, line)) {
            const size_t first = line.find_first_not_of(" \t\r");
            if (first == std::string::npos) continue;
            std::string name = line.substr(first, line.find_last_not_of(" \t\r") - first + 1);
            if (std::find(config.rotationWorlds.begin(), config.rotationWorlds.end(), name) ==
                config.rotationWorlds.end()) {
                config.rotationWorlds.push_back(std::move(name));
            }
        }
        config.rotationHomeWorld = rotationHome_;
        config.rotationSeedStorageWorld = rotationStorage_;
        config.rotationBlockId = static_cast<uint16_t>(std::clamp(rotationBlockId_, 0, 65535));
        config.rotationSeedId = static_cast<uint16_t>(std::clamp(rotationSeedId_, 0, 65535));
        config.rotationFarmSeconds = static_cast<uint32_t>(std::clamp(rotationFarmSeconds_, 30, 3600));
        config.rotationHomeSeconds = static_cast<uint32_t>(std::clamp(rotationHomeSeconds_, 10, 3600));
        config.rotationSeedDropAmount = static_cast<uint32_t>(std::clamp(rotationSeedDropAmount_, 1, 200));
        config.rotationSeedStorageThreshold = static_cast<uint32_t>(rotationSeedThreshold_);
        config.rotationRestSeconds = static_cast<uint32_t>(rotationRestSeconds_);
        config.rotationGemLimit = static_cast<uint32_t>(rotationGemLimit_);
        bot.updateConfig(config);
        if (context.app != nullptr && context.app->bots != nullptr) {
            return context.app->bots->save();
        }
        return core::Status::ok();
    };

    const auto editNumber = [&](const char* label, int& value, int min, int max) {
        ImGui::TextUnformatted(label);
        ImGui::PushID(label);
        ImGui::SetNextItemWidth(-1.0f);
        const bool changed = ImGui::InputInt("##value", &value);
        if (ImGui::IsItemDeactivatedAfterEdit() || (changed && !ImGui::IsItemActive())) {
            value = std::clamp(value, min, max);
            edited = true;
        }
        ImGui::PopID();
    };

    if (rotationTab_ == 0) {
        const float width = ImGui::GetContentRegionAvail().x;
        const bool side = width >= 520.0f;
        const float column = side ? (width - ImGui::GetStyle().ItemSpacing.x) * 0.5f : 0.0f;
        if (beginCard("rotation_options", "Options", column)) {
            bool toggle = enabled;
            const bool online = zephyr::bot::isOnline(bot.state());
            const bool busy = !automation->idle();
            ImGui::BeginDisabled(!enabled && (!online || busy));
            if (toggleSwitch("enable_rotation", "Enable rotation", toggle)) {
                if (!toggle) {
                    static_cast<void>(automation->cancelTaskNamed("farm rotation"));
                    rotationStatus_.clear();
                } else {
                    core::Status result = save();
                    auto plan = zephyr::bot::rotationPlanFromConfig(config);
                    const auto* seed = bot.items() != nullptr ? bot.items()->find(plan.seedId) : nullptr;
                    if (result.isOk() && (plan.farms.empty() || seed == nullptr || !seed->isSeedItem())) {
                        result = core::Error(core::ErrorCode::INVALID_ARGUMENT,
                                             "Add a farm world and a valid seed ID in Farm");
                    }
                    if (result.isOk()) {
                        result = automation->enqueue(
                            std::make_shared<zephyr::bot::FarmRotationTask>(std::move(plan)), 1);
                    }
                    rotationStatus_ = result.isOk() ? "" : std::string(result.error().message());
                    rotationStatusKind_ = StatusKind::Error;
                }
            }
            ImGui::EndDisabled();
            if (!enabled && !online) mutedText("Connect the bot to start rotation.");
            if (!enabled && online && busy) mutedText("Stop the active task to start rotation.");
            edited |= toggleSwitch("rotation_collect", "Collect farm drops", config.autoFarm.autoCollect);
            edited |= toggleSwitch("rotation_ignore_plant", "Ignore plant", config.rotationIgnorePlant);
            edited |= toggleSwitch("rotation_enable_pnb", "PnB in Home", config.rotationPnbInHome);
        }
        endCard();

        if (side) ImGui::SameLine();
        if (beginCard("rotation_information", "Information", column)) {
            propertyRow("Level", std::to_string(bot.level()));
            propertyRow("Gems", std::to_string(bot.gems()) + (config.rotationGemLimit > 0
                ? " / " + std::to_string(config.rotationGemLimit) : ""));
            const std::string status = !enabled ? "Stopped"
                : automation->currentTaskName() == "farm rotation"
                    ? zephyr::bot::toString(automation->currentTaskState()) : "Queued";
            propertyRow("Rotation status", status);
            propertyRow("Current world", bot.hasWorld() ? bot.world().name() : "EXIT");
        }
        endCard();
        if (beginCard("rotation_settings", "Settings")) {
            const auto* items = bot.items();
            const auto* seed = items != nullptr ? items->find(config.rotationSeedId) : nullptr;
            propertyRow("Seed", seed != nullptr && seed->isSeedItem() ? seed->name : "Choose in Farm");
            propertyRow("Farm worlds", std::to_string(config.rotationWorlds.size()));
            propertyRow("Home PnB", !config.rotationPnbInHome || config.rotationHomeWorld.empty() || config.rotationBlockId == 0
                                        ? "Off" : config.rotationHomeWorld);
            propertyRow("Seed storage", config.rotationSeedStorageWorld.empty()
                                            ? "Off" : config.rotationSeedStorageWorld);
            editNumber("Stop at gem balance (0 = off)", rotationGemLimit_, 0, 1000000000);
            editNumber("Rest between farms, seconds (0 = off)", rotationRestSeconds_, 0, 3600);
            if (enabled) mutedText("Plan changes apply the next time rotation starts.");
        }
        endCard();
    } else if (rotationTab_ == 1) {
        if (beginCard("rotation_farm_worlds", "Farm worlds")) {
            mutedText("Enter one world per line, in rotation order. Use WORLD or WORLD|DOORID.");
            ImGui::PushID("rotation_farms");
            textArea("##worlds", rotationFarms_, ImVec2(-1.0f, space(26)));
            edited |= ImGui::IsItemDeactivatedAfterEdit();
            ImGui::PopID();
            editNumber("Seed ID", rotationSeedId_, 0, 65535);
            editNumber("Seconds per farm world", rotationFarmSeconds_, 30, 3600);
        }
        endCard();
        if (beginCard("rotation_home_pnb", "PnB in Home")) {
            ImGui::TextUnformatted("Home world");
            textField("rotation_home", rotationHome_, "Optional", 0, -1.0f);
            edited |= ImGui::IsItemDeactivatedAfterEdit();
            editNumber("Block ID", rotationBlockId_, 0, 65535);
            editNumber("PnB duration (seconds)", rotationHomeSeconds_, 10, 3600);
        }
        endCard();
    } else {
        if (beginCard("rotation_seed_storage", "Seed storage")) {
            ImGui::TextUnformatted("Storage world");
            textField("rotation_storage", rotationStorage_, "Optional", 0, -1.0f);
            edited |= ImGui::IsItemDeactivatedAfterEdit();
            editNumber("Seeds to keep", rotationSeedDropAmount_, 1, 200);
            editNumber("Visit storage at seed count (0 = whenever there is excess)",
                       rotationSeedThreshold_, 0, 200);
        }
        endCard();
    }

    if (edited) {
        const core::Status result = save();
        rotationStatus_ = result.isOk() ? "" : result.error().toString();
        rotationStatusKind_ = StatusKind::Error;
    }
    if (!rotationStatus_.empty()) coloredText(rotationStatus_, rotationStatusKind_, true);
}

void BotDetailPanel::drawDirtFarm(zephyr::bot::Bot& bot, PanelContext& context) {
    if (beginCard("dirt_farm")) {
        auto& worldOptions = dirtFarmWorldOptions_[bot.id()];
        auto& bots = *context.app->bots;
        auto* automation = bot.automation();
        const bool teamRunning = worldTeamRunning(bots, worldOptions.team);
        const bool running = teamRunning ||
            (automation != nullptr && automation->hasTaskNamed(bot::DirtFarmTask::kName));
        const bool available = automation != nullptr && automation->idle();
        if (automation != nullptr && !running && worldOptions.failuresAtEnable) {
            if (automation->stats().failed > *worldOptions.failuresAtEnable) {
                const auto history = automation->history();
                if (!history.empty() && history.back().starts_with("could not start dirt-farm: ")) {
                    worldOptions.status = history.back();
                }
            }
            worldOptions.failuresAtEnable.reset();
        }
        auto& webhook = dirtFarmWebhookUrls_[bot.id()];
        auto blocker = worldSetupBlocker(bot, worldOptions.setup);
        if (blocker.empty()) blocker = worldTeamBlocker(bots, worldOptions.team);
        const bool ready = available && blocker.empty();
        const char* hint = running ? "Stop after the current action." : !available
            ? "Stop the other automation first." : blocker.empty()
            ? "Start Dirt Farm." : blocker.c_str();
        if (automationToggle("enable_dirt_farm", running, ready, hint)) {
            if (running) {
                if (teamRunning) {
                    stopWorldTeam(bots, worldOptions.team);
                    worldOptions.status = "Team stopped";
                } else {
                    const auto status = automation->cancelTaskNamed(bot::DirtFarmTask::kName);
                    worldOptions.status = status.isOk() ? "Stopped" : status.error().toString();
                }
                worldOptions.failuresAtEnable.reset();
            } else {
                zephyr::bot::DirtFarmTask::Completion completion;
                if (webhook.front() != '\0') {
                    const std::string url = webhook.data();
                    const auto parsed = net::parseUrl(url);
                    if (context.app == nullptr || !parsed.hasValue() || !parsed.value().secure) {
                        worldOptions.status = "Enter an HTTPS webhook URL or leave the field empty.";
                        coloredText(worldOptions.status, StatusKind::Warning, true);
                        endCard();
                        return;
                    }
                    completion = [tasks = &context.app->tasks, url](zephyr::bot::Bot& finishedBot) {
                        const std::string message = "Dirt Farm complete in " + finishedBot.world().name();
                        const std::string body = core::JsonValue::object({
                            {"content", message},
                            {"allowed_mentions", core::JsonValue::object({{"parse", core::JsonValue::array()}})}
                        }).dump(-1);
                        const auto queued = tasks->submit([url, body] {
                            net::HttpClient http;
                            net::HttpRequest request;
                            request.method = net::HttpRequest::Method::Post;
                            request.url = url;
                            request.body = body;
                            request.contentType = "application/json";
                            request.timeoutMs = 5000;
                            request.followRedirects = false;
                            const auto response = http.perform(request);
                            if (!response.hasValue() || !response.value().ok()) {
                                LUM_WARN(kSubsystem, "Dirt Farm webhook delivery failed");
                            }
                        }, core::TaskPriority::Low);
                        if (!queued.isOk()) finishedBot.logGame("Dirt Farm webhook could not be queued");
                    };
                }
                const size_t workers = worldOptions.team.helpers.size() + 1;
                auto team = workers > 2 ? std::make_shared<bot::DirtFarmTeam>(workers, std::move(completion)) : nullptr;
                auto task = team ? std::make_shared<bot::DirtFarmTask>(team, 0) :
                    std::make_shared<bot::DirtFarmTask>(std::move(completion), true);
                const auto failedBefore = automation->stats().failed;
                const auto status = startWorldTeam(bots, bot, worldOptions.team, worldOptions.setup,
                    std::move(task), [team, worker = size_t{1}]() mutable {
                        if (team) {
                            return std::make_shared<bot::DirtFarmTask>(team, worker++);
                        }
                        return std::make_shared<bot::DirtFarmTask>(bot::DirtFarmTask::Completion{}, true);
                    });
                worldOptions.status = status.isOk() ? std::string{} : status.error().toString();
                if (status.isOk()) worldOptions.failuresAtEnable = failedBefore;
            }
        }
        if (!worldOptions.status.empty()) mutedText(worldOptions.status, true);
        if (running) coloredText("Automation active", StatusKind::Running);
        if (!running && !ready) mutedText(hint, true);

        drawWorldAutomationSettings(bots, bot, worldOptions.setup, worldOptions.team, running);

        ImGui::Separator();
        if (!worldOptions.setup.randomWorld && ImGui::CollapsingHeader("Join a random world manually")) {
            ImGui::BeginDisabled(running);
            ImGui::Checkbox("No Numbers", &worldOptions.noNumbers);
            constexpr int minLength = 5;
            constexpr int maxLength = 20;
            ImGui::SetNextItemWidth(ImGui::GetFrameHeight() * 3.5f);
            ImGui::InputInt("World name length", &worldOptions.length, 1, 1,
                            ImGuiInputTextFlags_CharsDecimal);
            if (!ImGui::IsItemActive()) {
                worldOptions.length = std::clamp(worldOptions.length, minLength, maxLength);
            }
            ImGui::EndDisabled();
            const bool validLength = worldOptions.length >= minLength && worldOptions.length <= maxLength;
            if (actionButton(icon::World, "Join Random World",
                             validLength && available && !running &&
                                 zephyr::bot::isOnline(bot.state()),
                             "Generate a world name with 5â€“20 characters and request one join.",
                             0, ImGui::GetContentRegionAvail().x)) {
                constexpr std::string_view alphabet = "ABCDEFGHIJKLMNOPQRSTUVWXYZ0123456789";
                const size_t poolSize = worldOptions.noNumbers ? 26 : alphabet.size();
                thread_local std::mt19937 generator(std::random_device{}());
                std::uniform_int_distribution<size_t> pick(0, poolSize - 1);
                std::string name(static_cast<size_t>(worldOptions.length), ' ');
                for (char& character : name) {
                    character = alphabet[pick(generator)];
                }
                const auto status = bot.warp(name, false);
                worldOptions.status = status.isOk() ? "Joining " + name : status.error().toString();
            }
        }
        if (ImGui::CollapsingHeader("Notifications")) {
            ImGui::BeginDisabled(running);
            ImGui::SetNextItemWidth(-1.0f);
            ImGui::InputTextWithHint("##dirt_farm_webhook", "Webhook URL (optional)",
                                     webhook.data(), webhook.size(), ImGuiInputTextFlags_Password);
            ImGui::EndDisabled();
        }
    }
    endCard();
}

void BotDetailPanel::drawCookingRecipes(zephyr::bot::Bot& bot, PanelContext& context) {
    using namespace game::cooking;
    const auto recipes = catalogue();
    auto config = bot.configSnapshot();
    auto& settings = config.cooking;
    const auto selected = std::ranges::find(recipes, std::string_view(settings.recipe), &Recipe::name);
    const Recipe* recipe = selected == recipes.end() ? &recipes.front() : &*selected;
    const auto* items = bot.items();
    if (beginCard("cooking_recipes")) {
        auto& manager = *bot.automation();
        auto task = cookingTasks_.find(bot.id());
        const bool running = task != cookingTasks_.end() && manager.hasTask(task->second);
        bool changed = false;
        ImGui::BeginDisabled(running);
        int heatIndex = std::clamp(settings.heat - 1, 0, 2);
        if (beginCard("cook_ovens", icon::label(icon::Layers, "Oven tiles"))) {
            {
                const auto* player = bot.localPlayer();
                const bool canPick = bot.hasWorld() && player != nullptr && items != nullptr;
                constexpr int cols = 9;
                constexpr int rows = 7;
                const auto& world = bot.world().world();
                const std::string worldName = world.name();
                const bool hasCookPosition = settings.world == worldName && settings.cookX >= 0 &&
                                             settings.cookY >= 0;
                const int playerX = player != nullptr ? player->x : 0;
                const int playerY = player != nullptr ? player->y : 0;
                const int originX = (hasCookPosition ? settings.cookX : playerX) - cols / 2;
                const int originY = (hasCookPosition ? settings.cookY : playerY) - rows / 2;
                std::vector<GridCell> cells;
                cells.reserve(cols * rows);
                {
                    const auto guard = world.readGuard();
                    for (int i = 0; i < cols * rows; ++i) {
                        const auto position = std::pair{originX + i % cols, originY + i / cols};
                        const auto* tile = canPick ? world.tile(position.first, position.second) : nullptr;
                        GridCell cell;
                        cell.value = i;
                        cell.enabled = tile != nullptr && isSupportedOven(*tile, *items);
                        cell.lit = cell.enabled && settings.world == worldName &&
                            std::ranges::find(settings.ovens, position) != settings.ovens.end();
                        cell.glyph = cell.enabled ? "o" : nullptr;
                        cell.tooltip = cell.enabled ? items->nameOf(tile->foreground) + " (" +
                            std::to_string(position.first) + ", " + std::to_string(position.second) + ")" : "";
                        cells.push_back(std::move(cell));
                    }
                }

                const float gap = std::max(1.0f, ImGui::GetStyle().ItemSpacing.x * 0.25f);
                const float width = ImGui::GetContentRegionAvail().x;
                const float cellSize = std::clamp((width - gap * (cols - 1)) / cols, 8.0f, space(6));
                const float gridWidth = cols * cellSize + gap * (cols - 1);
                const float inset = std::max(0.0f, (width - gridWidth) * 0.5f);
                ImGui::Indent(inset);
                int picked = -1;
                if (reachGrid("oven_tiles", cells, cols, picked, cellSize)) {
                    changed |= toggleCookingOven(settings, worldName,
                                                 {originX + picked % cols, originY + picked / cols});
                }
                ImGui::Unindent(inset);
            }
            ImGui::BeginDisabled(!bot.hasWorld() || context.atlas == nullptr);
            if (ImGui::Button("Select Tiles")) {
                cookingPickerBot_ = bot.id();
                cookingPickerWorld_ = bot.worldGeneration();
                worldTab_ = 0;
                tab_ = 1;
            }
            ImGui::EndDisabled();
            ImGui::SameLine();
            ImGui::BeginDisabled(settings.ovens.empty());
            if (ImGui::Button("Clear Tiles")) {
                settings.ovens.clear();
                settings.world.clear();
                changed = true;
            }
            ImGui::EndDisabled();
            ImGui::SameLine();
            ImGui::Text("%zu ovens", settings.ovens.size());
        }
        endCard();

        const float panelWidth = ImGui::GetContentRegionAvail().x;
        const bool sideBySide = panelWidth >= space(103);
        const float leftWidth = sideBySide ? (panelWidth - ImGui::GetStyle().ItemSpacing.x) * 0.45f : 0.0f;
        if (beginCard("cook_recipe", icon::label(icon::Settings, "Recipe"), leftWidth)) {
            ImGui::SetNextItemWidth(-1.0f);
            if (ImGui::BeginCombo("##cooking_recipe", recipe->name.data())) {
                searchInput("##recipe_search", cookingRecipeSearch_, "Search recipes");
                for (const auto& candidate : recipes) {
                    const auto match = std::ranges::search(candidate.name, cookingRecipeSearch_,
                        [](unsigned char a, unsigned char b) { return std::tolower(a) == std::tolower(b); });
                    if (!cookingRecipeSearch_.empty() && match.empty()) continue;
                    if (ImGui::Selectable(candidate.name.data(), recipe == &candidate)) {
                        recipe = &candidate;
                        settings.recipe = candidate.name;
                        changed = true;
                    }
                }
                ImGui::EndCombo();
            }
            const char* heatNames[] = {"Low heat", "Medium heat", "High heat"};
            ImGui::SetNextItemWidth(-1.0f);
            if (ImGui::Combo("##cook_heat", &heatIndex, heatNames, IM_ARRAYSIZE(heatNames))) {
                settings.heat = heatIndex + 1;
                changed = true;
            }
            changed |= toggleSwitch("cooking_seasoning", "Seasoning", settings.seasoning);
        }
        endCard();
        if (sideBySide) ImGui::SameLine();
        if (beginCard("cook_worlds", icon::label(icon::World, "Worlds"))) {
            changed |= textField("cook_storage_world", settings.storageWorld, "Ingredient storage world", 0,
                                 ImGui::GetContentRegionAvail().x);
            changed |= textField("cook_output_world", settings.outputWorld, "Food storage world", 0,
                                 ImGui::GetContentRegionAvail().x);
            int position[] = {settings.cookX, settings.cookY};
            propertyRow("Cook world", settings.world.empty() ? "â€”" : settings.world);
            const auto& style = ImGui::GetStyle();
            const float getPosWidth = ImGui::CalcTextSize("Get Pos").x +
                                      2.0f * style.FramePadding.x + style.ItemSpacing.x;
            ImGui::SetNextItemWidth(std::max(1.0f, ImGui::GetContentRegionAvail().x - getPosWidth));
            if (ImGui::InputInt2("##cook_position", position)) {
                settings.cookX = std::clamp(position[0], -1, game::kMaxDimension - 1);
                settings.cookY = std::clamp(position[1], -1, game::kMaxDimension - 1);
                changed = true;
            }
            setTooltip("Cooking position X / Y");
            ImGui::SameLine();
            ImGui::BeginDisabled(!bot.hasWorld() || bot.world().name() != settings.world ||
                                 bot.localPlayer() == nullptr);
            if (ImGui::Button("Get Pos")) {
                if (const auto* player = bot.localPlayer()) {
                    settings.cookX = player->x;
                    settings.cookY = player->y;
                    changed = true;
                }
            }
            ImGui::EndDisabled();
        }
        endCard();
        ImGui::EndDisabled();
        if (changed && context.app != nullptr && context.app->bots != nullptr) {
            bot.updateConfig(config);
            static_cast<void>(context.app->bots->save());
        }

        if (ImGui::CollapsingHeader("Ingredients and timing")) {
            const auto heat = static_cast<Heat>(heatIndex + 1);
            ImGui::Text("Finish %.3f s", millisecondsAtHeat(recipe->finishLowMs, heat) / 1000.0);
            if (items != nullptr) {
                const auto stock = inspectStock(*recipe, *items, bot.inventory(), settings.seasoning);
                if (stock.allItemsResolved) ImGui::Text("Cycles from inventory: %u", stock.maxCycles);
                else mutedText("Full item catalogue required for inventory matching.");
                if (ImGui::BeginTable("##cook_ingredients", 3, ImGuiTableFlags_RowBg)) {
                    ImGui::TableSetupColumn("Ingredient");
                    ImGui::TableSetupColumn("Time");
                    ImGui::TableSetupColumn("Have / Need");
                    ImGui::TableHeadersRow();
                    for (const auto& line : stock.ingredients) {
                        const auto& ingredient = *line.ingredient;
                        ImGui::TableNextRow();
                        ImGui::TableNextColumn();
                        ImGui::TextWrapped("%s", ingredient.item.data());
                        ImGui::TableNextColumn();
                        if (ingredient.timing == Timing::Intermediate) ImGui::TextUnformatted("Mix for Salsa");
                        else if (ingredient.timing == Timing::Seasoning) ImGui::TextUnformatted("Seasoning");
                        else if (ingredient.timing == Timing::Anytime) ImGui::TextUnformatted("Anytime");
                        else ImGui::Text("%.3f s", millisecondsAtHeat(ingredient.lowMs, heat) / 1000.0);
                        ImGui::TableNextColumn();
                        if (line.id == 0) {
                            mutedText("Unknown item");
                        } else {
                            coloredText(std::to_string(line.available) + " / " + std::to_string(line.totalRequired),
                                        line.available < line.totalRequired ? StatusKind::Warning : StatusKind::Neutral);
                        }
                    }
                    ImGui::EndTable();
                }
            }
        }
        const bool usesIntermediate = std::ranges::any_of(recipe->ingredients, [](const auto& ingredient) {
            return ingredient.timing == Timing::Intermediate;
        });
        if (usesIntermediate) mutedText("Salsa requires manual cooking.");
        const bool canStart = !usesIntermediate && manager.idle() && bot.hasWorld() &&
            bot.world().name() == settings.world && !settings.ovens.empty() && items != nullptr;
        bool enabled = running;
        ImGui::BeginDisabled(!running && !canStart);
        if (toggleSwitch("enable_cook", "Auto Cook", enabled) && enabled) {
            settings.recipe = recipe->name;
            auto cooking = std::make_shared<bot::AutoCookTask>(settings);
            const auto queued = manager.enqueue(cooking, 1);
            if (queued.isOk()) {
                cookingTasks_[bot.id()] = std::move(cooking);
                task = cookingTasks_.find(bot.id());
            } else {
                notify(queued.error().toString(), StatusKind::Error);
            }
        } else if (running && !enabled && task != cookingTasks_.end()) {
            static_cast<void>(manager.cancelTask(task->second));
        }
        ImGui::EndDisabled();
        if (task != cookingTasks_.end()) {
            const auto progress = task->second->progress();
            ImGui::ProgressBar(progress.fraction, ImVec2(-1.0f, 0.0f));
            ImGui::TextWrapped("%s", progress.status.c_str());
            ImGui::Text("Cooked %u  |  Failed %u", progress.succeeded, progress.failed);
            if (!progress.finished && progress.remainingMs > 0)
                ImGui::Text("Time left %.1f s", progress.remainingMs / 1000.0);
        }
    }
    endCard();
}

void BotDetailPanel::drawFarm(zephyr::bot::Bot& bot, PanelContext& context) {
    drawReachGrids(bot, context, 0.0f);
}

void BotDetailPanel::drawChatSpam(zephyr::bot::Bot& bot, PanelContext& context) {
    // Chat spammer (owner request 2026-10-19). Values persist per bot; *running*
    // is session state, so nothing is sent until Start is pressed â€” the same rule
    // as `bots.auto_start`. Its own sub-tab since 2026-10-30: it used to be the
    // last card of the Farm tab, under the farm switches and the pacing sliders,
    // with nothing to do with either.
    if (beginCard("chat_spam", "")) {
        // Seeded once per bot: rewriting the field every frame would fight the
        // user's cursor, the same reason the proxy fields are seeded once.
        if (chatSpamBotId_ != bot.id()) {
            chatSpamBotId_ = bot.id();
            chatSpamStatus_.clear();
            const zephyr::bot::BotConfig::ChatSpamSettings& stored = bot.config().chatSpam;
            chatSpamIntervalMs_ = static_cast<int>(stored.intervalMs);
            chatSpamRandomInterval_ = stored.randomInterval;
            chatSpamMessages_.clear();
            for (const std::string& line : stored.messages) {
                if (!chatSpamMessages_.empty()) {
                    chatSpamMessages_.push_back('\n');
                }
                chatSpamMessages_ += line;
            }
        }

        bool changed = false;
        bool committed = false;
        bool ended = false;
        changed |= delaySlider("spam_interval", "Repeat every", chatSpamIntervalMs_, 500, 60000, 0.0f, &ended);
        committed |= ended;
        setTooltip("The floor between two lines. The bot's own chat pacing still applies on "
                   "top, so the real interval is the longer of the two.");
        if (toggleSwitch("spam_random_interval", "Random interval (+0â€“50%)",
                         chatSpamRandomInterval_)) {
            changed = true;
            committed = true;
        }
        sectionHeader("Messages");
        const float messageHeight = std::clamp(ImGui::GetContentRegionAvail().y * 0.38f,
                                               100.0f, 220.0f);
        changed |= textArea("##spam_messages", chatSpamMessages_,
                            ImVec2(ImGui::GetContentRegionAvail().x, messageHeight));
        committed |= ImGui::IsItemDeactivatedAfterEdit();

        // Chat is game text, so a backtick plus one of the game's palette
        // characters is a colour (`` `1 `` red, `` `2 `` green, ...) and a
        // doubled backtick ends it. The field above necessarily holds
        // the markup; this box paints it through the same renderer the Logs view
        // uses, so a colour is visible before a bot says it in-world.
        const std::vector<std::string> previewLines = splitChatLines(chatSpamMessages_);
        if (!previewLines.empty() && ImGui::CollapsingHeader("Preview")) {
            const Palette previewPalette = palette();
            ImGui::PushStyleColor(ImGuiCol_ChildBg,
                                  ImVec4(previewPalette.surfaceOverlay.x, previewPalette.surfaceOverlay.y,
                                         previewPalette.surfaceOverlay.z, 1.0f));
            const float previewRows = std::min(static_cast<float>(previewLines.size()), 6.0f);
            if (ImGui::BeginChild(
                    "##spam_preview",
                    ImVec2(0.0f, previewRows * ImGui::GetTextLineHeightWithSpacing() +
                                     ImGui::GetStyle().WindowPadding.y * 2.0f),
                    ImGuiChildFlags_Borders)) {
                for (const std::string& line : previewLines) {
                    growtopiaText(line, ImGui::GetColorU32(ImGuiCol_Text));
                }
            }
            ImGui::EndChild();
            ImGui::PopStyleColor();
        }
        if (changed) {
            zephyr::bot::BotConfig::ChatSpamSettings settings = bot.config().chatSpam;
            settings.intervalMs = static_cast<uint32_t>(std::max(chatSpamIntervalMs_, 500));
            settings.randomInterval = chatSpamRandomInterval_;
            settings.messages = splitChatLines(chatSpamMessages_);
            // One door: this writes config_.chatSpam, which is what save()
            // serializes, so an edit cannot be lost by a later save.
            bot.setChatSpam(settings);
        }
        if (committed && context.app != nullptr && context.app->bots != nullptr) {
            // Save on the end of an edit, not per frame: a drag would otherwise
            // rewrite bots.json dozens of times.
            static_cast<void>(context.app->bots->save());
        }

        const bool active = bot.chatSpamSentCount().has_value();
        if (automationToggle("enable_spam", active, true)) {
            if (active) {
                bot.stopChatSpam();
                chatSpamStatus_.clear();
            } else {
                const auto started = bot.startChatSpam();
                chatSpamStatus_ = started.isOk() ? std::string{} : started.error().message();
            }
        }
        if (!chatSpamStatus_.empty()) coloredText(chatSpamStatus_, StatusKind::Warning);
        if (const auto sent = bot.chatSpamSentCount()) propertyRow("Sent", std::to_string(*sent));
    }
    endCard();
}

void BotDetailPanel::drawPlantHarvest(zephyr::bot::Bot& bot, PanelContext& context) {
    if (beginCard("plant_harvest", "")) {
        auto config = bot.configSnapshot();
        auto& plan = config.plantHarvest;
        auto& automation = *bot.automation();
        const bool running = automation.hasTaskNamed(zephyr::bot::PlantHarvestTask::kName);
        ImGui::BeginDisabled(running);
        const auto worldField = [](std::string& target, float width) {
            const size_t separator = target.find_first_of("|:");
            std::string world = target.substr(0, separator);
            std::string door = separator == std::string::npos ? std::string{} : target.substr(separator + 1);
            const float gap = ImGui::GetStyle().ItemSpacing.x;
            const float worldWidth = std::max(1.0f, (width - gap) * 0.6f);
            bool edited = textField("world", world, "World name", 0, worldWidth);
            ImGui::SameLine();
            edited |= textField("door", door, "Door ID (optional)", 0, std::max(1.0f, width - worldWidth - gap));
            if (edited) target = door.empty() ? std::move(world) : world + "|" + door;
            return edited;
        };
        sectionHeader("Farm worlds");
        if (plan.farms.empty()) plan.farms.emplace_back();
        bool edited = false;
        const ImGuiStyle& style = ImGui::GetStyle();
        const float removeWidth = ImGui::CalcTextSize("-").x + 2.0f * style.FramePadding.x;
        for (size_t i = 0; i < plan.farms.size(); ++i) {
            ImGui::PushID(static_cast<int>(i));
            const bool canRemove = plan.farms.size() > 1;
            const float width = ImGui::GetContentRegionAvail().x -
                (canRemove ? removeWidth + style.ItemSpacing.x : 0.0f);
            edited |= worldField(plan.farms[i], width);
            bool remove = false;
            if (canRemove) {
                ImGui::SameLine();
                remove = ImGui::Button("-");
                setTooltip("Remove this farm world");
            }
            ImGui::PopID();
            if (remove) {
                plan.farms.erase(plan.farms.begin() + static_cast<ptrdiff_t>(i));
                edited = true;
                break;
            }
        }
        if (ImGui::Button("+ Add Farm")) {
            plan.farms.emplace_back();
            edited = true;
        }
        ImGui::TextUnformatted("Storage World");
        ImGui::PushID("storage");
        edited |= worldField(plan.storage, ImGui::GetContentRegionAvail().x);
        ImGui::PopID();
        edited |= toggleSwitch("plant_splice", "Enable Splice", plan.splice);
        const auto seedField = [&](const char* label, uint16_t& id) {
            int value = id;
            if (!ImGui::InputInt(label, &value)) return;
            id = static_cast<uint16_t>(std::clamp(value, 0, 65535));
            edited = true;
        };
        seedField(plan.splice ? "First Seed ID" : "Seed ID", plan.seed);
        if (plan.splice) seedField("Second Seed ID", plan.spliceSeed);
        ImGui::EndDisabled();
        if (edited) {
            bot.updateConfig(config);
            if (context.app != nullptr && context.app->bots != nullptr) {
                const auto saved = context.app->bots->save();
                if (!saved.isOk()) bot.log(core::LogLevel::Warn, "Plant: %s", saved.error().toString().c_str());
            }
        }

        const auto valid = zephyr::bot::PlantHarvestTask(plan).validate(bot);
        const bool online = zephyr::bot::isOnline(bot.state());
        const bool available = automation.idle();
        if (automationToggle("enable_plant", running, online && available && valid.isOk())) {
            const auto result = running ? automation.cancelTaskNamed(zephyr::bot::PlantHarvestTask::kName)
                : automation.enqueue(std::make_shared<zephyr::bot::PlantHarvestTask>(plan), 1);
            if (!result.isOk()) notify(result.error().toString(), StatusKind::Error);
        }
        if (!running) {
            if (!valid.isOk()) mutedText(std::string(valid.error().message()), true);
            else if (!online) mutedText("Connect the bot to enable Plant.");
            else if (!available) mutedText("Stop the active automation first.");
        }
    }
    endCard();
}

void BotDetailPanel::drawAutoFishing(zephyr::bot::Bot& bot, PanelContext& context) {
    // The rods and baits are a closed list from `Game/Items/FishingItems.hpp`.
    // A rod is a hand-slot wearable and a bait is a consumable, but both of
    // those categories also hold Pickaxes, Fists and every unrelated
    // consumable, so filtering by category is what put them in these
    // dropdowns. The ids were read out of the retail items.dat; nothing here
    // guesses from a name or falls back to item 0.
    zephyr::bot::BotConfig::AutoFishSettings settings = bot.config().autoFish;
    const zephyr::game::ItemDatabase* catalogue = bot.items();
    const bool running = bot.automation() != nullptr &&
                         bot.automation()->hasTaskNamed("auto-fish");
    bool changed = false;

    if (beginCard("autofish")) {
        // Every widget in this card is per bot, so switching bots cannot carry
        // an open popup or an active id from the previous one.
        ImGui::PushID(static_cast<int>(bot.id()));

        const uint32_t inventoryVersion = bot.inventory().version();
        if (!fishPicker_.valid || fishPicker_.botId != bot.id() ||
            fishPicker_.inventoryVersion != inventoryVersion) {
            const auto bag = bot.inventory().entries();
            // Read the version after the snapshot; a mutation racing the copy
            // leaves a stale tag, and the next frame simply rebuilds.
            const uint32_t version = bot.inventory().version();
            fishPicker_.botId = bot.id();
            fishPicker_.inventoryVersion = version;
            fishPicker_.bagEmpty = bag.empty();
            fishPicker_.rods = zephyr::game::fishing::owned(
                catalogue, bag, zephyr::game::fishing::ItemKind::Rod);
            fishPicker_.baits = zephyr::game::fishing::owned(
                catalogue, bag, zephyr::game::fishing::ItemKind::Bait);
            fishPicker_.valid = true;
        }
        const auto& rods = fishPicker_.rods;
        const auto& baits = fishPicker_.baits;
        const auto idIn = [](const std::vector<zephyr::game::fishing::OwnedItem>& items,
                             uint16_t id) {
            return std::any_of(items.begin(), items.end(),
                               [id](const zephyr::game::fishing::OwnedItem& item) {
                                   return item.id == id;
                               });
        };

        // Picker state belongs to this panel and bot, never to a function-static
        // slot shared by every bot or panel instance.
        if (pickingFishTile_ && fishPickingBotId_ != bot.id()) pickingFishTile_ = false;

        // A selection that is no longer in the loaded bag is cleared instead of
        // being thrown at the water: a stale id from an old bots.json can name
        // a Pickaxe. An empty bag is not pruned -- that is what an offline bot
        // looks like before its inventory arrives, and wiping the saved choice
        // there would make every restart lose it.
        if (!fishPicker_.bagEmpty) {
            if (settings.fishingRodItem != 0 && !idIn(rods, settings.fishingRodItem)) {
                settings.fishingRodItem = 0;
                changed = true;
                fishStatus_ = "The chosen rod is no longer in the bag";
                fishStatusKind_ = StatusKind::Warning;
            }
            if (settings.baitItem != 0 && !idIn(baits, settings.baitItem)) {
                settings.baitItem = 0;
                changed = true;
                fishStatus_ = "The chosen bait is no longer in the bag";
                fishStatusKind_ = StatusKind::Warning;
            }
        }

        const auto* chosenRod = [&rods](uint16_t id) -> const zephyr::game::fishing::OwnedItem* {
            for (const auto& item : rods) {
                if (item.id == id) return &item;
            }
            return nullptr;
        }(settings.fishingRodItem);
        const auto* chosenBait = [&baits](uint16_t id) -> const zephyr::game::fishing::OwnedItem* {
            for (const auto& item : baits) {
                if (item.id == id) return &item;
            }
            return nullptr;
        }(settings.baitItem);
        const auto optionText = [](const zephyr::game::fishing::OwnedItem& item, bool withCount) {
            return withCount ? item.name + " (" + std::to_string(item.count) + ")" : item.name;
        };

        if (fishPicker_.bagEmpty) {
            coloredText("No bait in inventory",
                        StatusKind::Warning, true);
        }

        const bool splitFishing = ImGui::GetContentRegionAvail().x >= space(100);
        const bool fishColumns = splitFishing && ImGui::BeginTable("fish_settings_columns", 2,
            ImGuiTableFlags_SizingStretchSame | ImGuiTableFlags_BordersInnerV);
        if (fishColumns) ImGui::TableNextColumn();
        ImGui::SeparatorText("Fishing Settings");
        ImGui::BeginDisabled(running);
        const float labelWidth = ImGui::CalcTextSize("Fishing rod").x;
        const float fieldX = ImGui::GetCursorPosX() + labelWidth + space(3);

        // Row content is drawn over the Selectable: an ImGui Image is not a
        // click target, so the selectable owns the whole row and the icon sits
        // inside it. The texture is the cache's cropped sprite (UV 0..1).
        const auto drawRow = [&](const zephyr::game::fishing::OwnedItem& item,
                                 bool selected, bool baitRow) -> bool {
            ImGui::PushID(static_cast<int>(item.id));
            const float rowHeight = std::max(ImGui::GetFrameHeight(), space(5));
            const bool clicked = ImGui::Selectable("##row", selected, ImGuiSelectableFlags_None,
                                                   ImVec2(0.0f, rowHeight));
            const ImVec2 min = ImGui::GetItemRectMin();
            ImDrawList* draw = ImGui::GetWindowDrawList();
            float textX = min.x + 4.0f;
            const float icon = rowHeight - 4.0f;
            const auto* definition = catalogue != nullptr ? catalogue->find(item.id) : nullptr;
            if (context.atlas != nullptr && definition != nullptr && icon > 0.0f) {
                auto state = zephyr::ui::AtlasTextures::EntryState::Missing;
                const auto sprite = context.atlas->acquireSprite(*definition, state);
                if (sprite.ready()) {
                    const ImGuiPlatformIO& platform = ImGui::GetPlatformIO();
                    if (platform.DrawCallback_SetSamplerNearest != nullptr) {
                        draw->AddCallback(platform.DrawCallback_SetSamplerNearest);
                    }
                    const ImVec2 iconMin(min.x + 2.0f, min.y + 2.0f);
                    draw->AddImage(ImTextureRef(sprite.texture), iconMin,
                                   ImVec2(iconMin.x + icon, iconMin.y + icon));
                    if (platform.DrawCallback_SetSamplerLinear != nullptr) {
                        draw->AddCallback(platform.DrawCallback_SetSamplerLinear);
                    }
                    textX = iconMin.x + icon + 6.0f;
                }
            }
            const std::string label = optionText(item, baitRow);
            const ImVec2 textSize = ImGui::CalcTextSize(label.c_str());
            draw->AddText(ImVec2(textX, min.y + (rowHeight - textSize.y) * 0.5f),
                          ImGui::GetColorU32(ImGuiCol_Text), label.c_str());
            ImGui::PopID();
            return clicked;
        };

        ImGui::AlignTextToFramePadding();
        ImGui::TextUnformatted("Fishing rod");
        ImGui::SameLine(fieldX);
        ImGui::SetNextItemWidth(-1.0f);
        ImGui::BeginDisabled(rods.empty());
        const std::string rodPreview = rods.empty() ? "No fishing rods available"
            : chosenRod != nullptr ? chosenRod->name
                                   : "Do not auto-equip";
        if (ImGui::BeginCombo("##fish_rod", rodPreview.c_str())) {
            if (ImGui::Selectable("Do not auto-equip", settings.fishingRodItem == 0)) {
                settings.fishingRodItem = 0;
                changed = true;
            }
            for (const auto& item : rods) {
                if (drawRow(item, settings.fishingRodItem == item.id, false)) {
                    settings.fishingRodItem = item.id;
                    changed = true;
                }
            }
            ImGui::EndCombo();
        }
        ImGui::EndDisabled();
        if (rods.empty() && ImGui::IsItemHovered(ImGuiHoveredFlags_AllowWhenDisabled)) {
            setTooltip("The bag holds no fishing rod.");
        }

        ImGui::AlignTextToFramePadding();
        ImGui::TextUnformatted("Bait");
        ImGui::SameLine(fieldX);
        ImGui::SetNextItemWidth(-1.0f);
        ImGui::BeginDisabled(baits.empty());
        const std::string baitPreview = baits.empty()
            ? "No fishing bait available"
            : chosenBait != nullptr ? optionText(*chosenBait, true) : "Select bait";
        if (ImGui::BeginCombo("##fish_bait", baitPreview.c_str())) {
            for (const auto& item : baits) {
                if (drawRow(item, settings.baitItem == item.id, true)) {
                    settings.baitItem = item.id;
                    changed = true;
                }
            }
            ImGui::EndCombo();
        }
        ImGui::EndDisabled();
        if (baits.empty() && ImGui::IsItemHovered(ImGuiHoveredFlags_AllowWhenDisabled)) {
            setTooltip("The bag holds no fishing bait.");
        }
        ImGui::EndDisabled();

        ImGui::BeginDisabled(running);
        int keepItem = settings.keepItem;
        ImGui::SeparatorText("Catch Storage");
        ImGui::TextUnformatted("Keep item ID");
        ImGui::SetNextItemWidth(-1.0f);
        if (ImGui::InputInt("##fish_keep", &keepItem, 0, 0)) {
            settings.keepItem = static_cast<uint16_t>(std::clamp(keepItem, 0, 65535));
            changed = true;
        }
        changed |= textField("fish_storage", settings.storageWorld, "Fish storage world (optional)");
        ImGui::EndDisabled();
        if (fishColumns) ImGui::TableNextColumn();
        ImGui::SeparatorText("World Settings");
        ImGui::TextUnformatted("Water tile (X, Y)");
        int waterPosition[] = {static_cast<int>(settings.tileX), static_cast<int>(settings.tileY)};
        ImGui::SetNextItemWidth(-1.0f);
        if (ImGui::InputInt2("##fish_water", waterPosition)) {
            settings.tileX = std::clamp(waterPosition[0], -1, game::kMaxDimension - 1);
            settings.tileY = std::clamp(waterPosition[1], -1, game::kMaxDimension - 1);
            changed = true;
        }
        if (ImGui::Button("Auto Detect##fish_auto")) {
            if (!bot.hasWorld()) {
                fishStatus_ = "Bot is not in a world";
                fishStatusKind_ = StatusKind::Warning;
            } else {
                const auto& world = bot.world().world();
                const auto* player = bot.localPlayer();
                const int32_t refX = player != nullptr ? player->x : world.width() / 2;
                const int32_t refY = player != nullptr ? player->y : world.height() / 2;
                const auto water = zephyr::game::fishing::nearestWaterTile(world, catalogue, refX, refY);
                if (water) {
                    const auto [x, y] = *water;
                    settings.tileX = x;
                    settings.tileY = y;
                    changed = true;
                    fishStatus_ = "Water detected at " + std::to_string(x) + ", " + std::to_string(y);
                    fishStatusKind_ = StatusKind::Success;
                } else {
                    fishStatus_ = "No water tile found in world";
                    fishStatusKind_ = StatusKind::Warning;
                }
            }
        }
        if (ImGui::IsItemHovered()) {
            setTooltip("Scan the world for the nearest water tile from the bot.");
        }

        ImGui::SameLine(0.0f, space(1));
        if (ImGui::Button(pickingFishTile_ ? "Cancel Pick##fish_pick" : "Pick Tile##fish_pick")) {
            pickingFishTile_ = !pickingFishTile_;
            fishPickingBotId_ = pickingFishTile_ ? bot.id() : 0;
        }
        if (ImGui::IsItemHovered()) {
            setTooltip("Click on the map preview below to select water tile.");
        }

        if (pickingFishTile_) {
            if (!bot.hasWorld()) {
                coloredText("Join a world to pick a water tile on the map.", StatusKind::Warning, true);
            } else if (context.atlas == nullptr) {
                emptyState("Sprite cache unavailable");
            } else {
                mutedText("Click any tile on the map below to select water coordinates:");
                fishCanvas_.allowClick = true;
                fishCanvas_.allowZoom = true;
                fishCanvas_.followPlayer = true;
                fishCanvas_.minTilePixels = 24.0f;
                fishCanvas_.minZoomTilePixels = 16.0f;
                fishCanvas_.gameLook = true;
                fishCanvas_.showGrid = true;
                fishCanvas_.dropScale = 0.52f;
                fishCanvas_.clickedX = -1;
                fishCanvas_.clickedY = -1;

                if (ImGui::BeginChild("##fish_picker_map", ImVec2(0.0f, 180.0f), ImGuiChildFlags_Borders,
                                      ImGuiWindowFlags_NoScrollbar | ImGuiWindowFlags_NoScrollWithMouse)) {
                    WorldCanvas canvas;
                    canvas.draw(bot, fishCanvas_, *context.atlas, 2, context.performanceMode,
                                context.hideJammerBotNames);
                }
                ImGui::EndChild();

                if (fishCanvas_.clickedX >= 0 && fishCanvas_.clickedY >= 0) {
                    settings.tileX = fishCanvas_.clickedX;
                    settings.tileY = fishCanvas_.clickedY;
                    changed = true;
                    pickingFishTile_ = false;
                    fishPickingBotId_ = 0;
                    fishStatus_ = "Picked tile " + std::to_string(settings.tileX) + ", " + std::to_string(settings.tileY);
                    fishStatusKind_ = StatusKind::Success;
                }
            }
        }

        ImGui::BeginDisabled(running);
        int stand[] = {settings.standX, settings.standY};
        ImGui::SeparatorText("Return Position");
        ImGui::SetNextItemWidth(-1.0f);
        if (ImGui::InputInt2("##fish_stand", stand)) {
            settings.standX = std::clamp(stand[0], -1, game::kMaxDimension - 1);
            settings.standY = std::clamp(stand[1], -1, game::kMaxDimension - 1);
            changed = true;
        }
        if (const auto* local = bot.localPlayer(); local != nullptr && ImGui::Button("Use current position##fish_stand")) {
            settings.standX = local->x;
            settings.standY = local->y;
            changed = true;
        }
        ImGui::EndDisabled();

        if (fishColumns) ImGui::EndTable();

        if (changed) {
            bot.setAutoFishSettings(settings);
            if (context.app != nullptr && context.app->bots != nullptr) {
                static_cast<void>(context.app->bots->save());
            }
        }

        const bool hasBait = settings.baitItem != 0 && idIn(baits, settings.baitItem);
        const bool hasRod =
            settings.fishingRodItem == 0 || idIn(rods, settings.fishingRodItem);
        const bool ready = hasBait && hasRod && bot.hasWorld();
        if (!ready && !fishPicker_.bagEmpty) {
            if (baits.empty()) {
                mutedText("No fishing bait available.", true);
            } else if (!hasBait) {
                mutedText("Choose a bait; the rod is optional.");
            } else if (!bot.hasWorld()) {
                mutedText("Join a world to find water.");
            }
        }
        ImGui::Spacing();
        if (beginToolbarRow("fish_actions")) {
            bool enabled = running;
            ImGui::BeginDisabled(!running && (!ready || !zephyr::bot::isOnline(bot.state())));
            if (toggleSwitch("enable_fish", "Auto Fishing", enabled)) {
                if (running) {
                    const core::Status stopped = bot.automation()->cancelTaskNamed("auto-fish");
                    fishStatus_ = stopped.isOk() ? "Stopped" : stopped.error().toString();
                    fishStatusKind_ = stopped.isOk() ? StatusKind::Idle : StatusKind::Error;
                } else {
                    const auto built = zephyr::bot::PresetLibrary::build("auto-fish", bot);
                    if (built.hasError()) {
                        fishStatus_ = built.error().toString();
                        fishStatusKind_ = StatusKind::Warning;
                    } else {
                        core::Status queued = core::Status::ok();
                        for (const zephyr::bot::TaskPtr& task : built.value()) {
                            queued = bot.automation()->enqueue(task);
                            if (!queued.isOk()) break;
                        }
                        fishStatus_ = queued.isOk() ? "Fishing" : queued.error().toString();
                        fishStatusKind_ = queued.isOk() ? StatusKind::Success : StatusKind::Warning;
                    }
                }
            }
            ImGui::EndDisabled();
        }
        endToolbarRow();
        if (!fishStatus_.empty()) coloredText(fishStatus_, fishStatusKind_);
        ImGui::PopID();
    }
    endCard();
}

void BotDetailPanel::drawReachGrids(zephyr::bot::Bot& bot, PanelContext& context,
                                    float cardWidth) {
    // Select tile offsets around the bot for placement and punching. The grid is
    // 5x5, so the bot can be told to farm two tiles away in any direction --
    // the reach the game's own build range allows.
    constexpr int kGrid = zephyr::bot::BotConfig::kPlaceBreakGrid;
    // The cell follows the spacing scale, so the grid grows with DPI instead of
    // staying a 28px cluster in a 150%-scaled card.
    const float kCell = std::max(26.0f, space(5));

    const uint32_t mask = bot.placeBreakMask();
    std::vector<GridCell> cells;
    cells.reserve(static_cast<size_t>(kGrid) * static_cast<size_t>(kGrid));
    for (int row = 0; row < kGrid; ++row) {
        for (int column = 0; column < kGrid; ++column) {
            GridCell cell;
            // value is the cell's flat index, and reachGrid() writes it back on
            // click; the click handler below toggles that cell's bit.
            cell.value = row * kGrid + column;
            // The middle is the bot's own tile; it is the anchor the other
            // twenty-four are read from, and nothing can be built there.
            // Disabled rather than selectable-and-refused, so a lay user cannot
            // pick a tile that silently does nothing.
            cell.anchor = row == kGrid / 2 && column == kGrid / 2;
            cell.enabled = !cell.anchor;
            cell.lit = !cell.anchor && (mask & (1u << cell.value)) != 0;
            cell.tooltip = "Tap to build here";
            cells.push_back(std::move(cell));
        }
    }

    if (beginCard("reach", "", cardWidth)) {
        const float gap = std::max(1.0f, ImGui::GetStyle().ItemSpacing.x * 0.25f);
        const float gridWidth = kCell * kGrid + gap * (kGrid - 1);
        int count = 0;
        const auto drawTiles = [&] {
            mutedText("Tiles");
            const float inset = std::max(0.0f, (ImGui::GetContentRegionAvail().x - gridWidth) * 0.5f);
            if (inset > 0.0f) ImGui::Indent(inset);
            int clicked = -1;
            if (reachGrid("place_break_pos", cells, kGrid, clicked, kCell)) {
                bot.togglePlaceBreakCell(clicked % kGrid, clicked / kGrid);
            }
            if (inset > 0.0f) ImGui::Unindent(inset);
            uint32_t shown = bot.placeBreakMask();
            if ((shown & zephyr::bot::BotConfig::kPlaceBreakCentreBit) != 0) {
                // Older cards let the centre be picked; the bot's own tile can never
                // take a block, so drop the bit instead of failing on it every pass.
                shown &= ~zephyr::bot::BotConfig::kPlaceBreakCentreBit;
                bot.setPlaceBreakMask(shown);
                if (context.app != nullptr && context.app->bots != nullptr) {
                    static_cast<void>(context.app->bots->save());
                }
            }
            // The count belongs to the grid, so it sits under the grid: at the far
            // right of a wide card it read as a caption for the whole card.
            for (int i = 0; i < kGrid * kGrid; ++i) {
                if (cells[static_cast<size_t>(i)].anchor) {
                    continue; // the bot's own tile is never part of the selection
                }
                count += (shown & (1u << i)) != 0 ? 1 : 0;
            }
            const std::string countText =
                count == 0 ? "no tiles picked"
                           : countLabel(static_cast<uint64_t>(count), "tile picked", "tiles picked");
            const float textWidth = ImGui::CalcTextSize(countText.c_str()).x;
            ImGui::SetCursorPosX(ImGui::GetCursorPosX() +
                    std::max(0.0f, (ImGui::GetContentRegionAvail().x - textWidth) * 0.5f));
            mutedText(countText);
        };
        const bool twoColumns = ImGui::GetContentRegionAvail().x >= gridWidth + space(44) &&
            ImGui::BeginTable("##farm_setup", 2, ImGuiTableFlags_SizingStretchProp);
        if (twoColumns) {
            ImGui::TableSetupColumn("Block", ImGuiTableColumnFlags_WidthStretch);
            ImGui::TableSetupColumn("Tiles", ImGuiTableColumnFlags_WidthFixed, gridWidth + space(2));
            ImGui::TableNextColumn();
        }
        sectionHeader("Farming item");
        const game::ItemDatabase* catalogue = bot.items();
        if (pnbItemBotId_ != bot.id()) {
            // Seeded once per bot, like the chat spammer: reseeding every frame
            // would overwrite the selection while the user changes it.
            pnbItemBotId_ = bot.id();
            const uint16_t saved = bot.placeBreakItem();
            pnbItemText_ = saved == 0 ? std::string() : std::to_string(saved);
        }
        // Parse the stored id once; the combo, the status line and Start all
        // read the same answer.
        uint32_t typedValue = 0;
        bool numeric = !pnbItemText_.empty();
        for (const char c : pnbItemText_) {
            if (c < '0' || c > '9' || typedValue > 65535) {
                numeric = false;
                break;
            }
            typedValue = typedValue * 10 + static_cast<uint32_t>(c - '0');
        }
        const uint16_t typedId = numeric && typedValue <= 0xFFFF
                                     ? static_cast<uint16_t>(typedValue)
                                     : uint16_t{0};
        const game::ItemDefinition* typedDefinition =
            (catalogue != nullptr && typedId != 0) ? catalogue->find(typedId) : nullptr;
        const bool isBlock = typedDefinition != nullptr &&
                             typedDefinition->actionType == game::itemType::kForegroundBlock;
        const uint32_t bagCount = typedId != 0 ? bot.inventory().countOf(typedId) : 0;
        const std::string typedName =
            typedDefinition != nullptr && !typedDefinition->name.empty()
                ? typedDefinition->name
                : "item #" + std::to_string(typedId);

        // The blocks the bot actually carries: the only ones it can place, so
        // the list itself enforces a rule a new user cannot know.
        std::vector<zephyr::game::Inventory::Entry> blocks;
        if (catalogue != nullptr) {
            for (const zephyr::game::Inventory::Entry& entry : bot.inventory().entries()) {
                const game::ItemDefinition* definition = catalogue->find(entry.id);
                if (definition != nullptr &&
                    definition->actionType == game::itemType::kForegroundBlock) {
                    blocks.push_back(entry);
                }
            }
        }
        const auto blockLabel = [&](const zephyr::game::Inventory::Entry& entry) {
            const std::string name = catalogue->nameOf(entry.id);
            return (name.empty() ? "item #" + std::to_string(entry.id) : name) + " (#" +
                   std::to_string(entry.id) + ")  x" + std::to_string(entry.count);
        };

        std::string chosenLabel = "Choose a block";
        for (const zephyr::game::Inventory::Entry& entry : blocks) {
            if (entry.id == typedId) {
                chosenLabel = blockLabel(entry);
            }
        }
        ImGui::SetNextItemWidth(ImGui::GetContentRegionAvail().x);
        const bool listOpen = ImGui::BeginCombo("##pnb_block", chosenLabel.c_str());
        if (listOpen) {
            for (const zephyr::game::Inventory::Entry& entry : blocks) {
                ImGui::PushID(static_cast<int>(entry.id));
                if (ImGui::Selectable(blockLabel(entry).c_str(), entry.id == typedId)) {
                    pnbItemText_ = std::to_string(entry.id);
                    bot.setPlaceBreakItem(entry.id);
                    if (context.app != nullptr && context.app->bots != nullptr) {
                        static_cast<void>(context.app->bots->save());
                    }
                }
                ImGui::PopID();
            }
            ImGui::EndCombo();
        }
        if (blocks.empty() && !bot.configSnapshot().placeBreakPunchOnly) {
            coloredText("No blocks in inventory", StatusKind::Warning, true);
        } else if (typedId != 0 && !isBlock) {
            coloredText(typedName + " cannot be placed", StatusKind::Warning, true);
        } else if (typedId != 0 && bagCount == 0) {
            coloredText(typedName + " is missing from inventory", StatusKind::Warning, true);
        }

        // The typed id is still there, folded away. A script user or someone
        // copying an id from the Database page keeps the old control without it
        // being the first thing a new user has to understand.
        if (ImGui::TreeNode("Advanced: use an item ID")) {
            static_cast<void>(textField("pnb_item_id", pnbItemText_, "Item id, e.g. 2",
                                        ImGuiInputTextFlags_CharsDecimal, 130.0f));
            const bool itemEdited = ImGui::IsItemDeactivatedAfterEdit();
            if (itemEdited) {
                bot.setPlaceBreakItem(typedId);
                if (context.app != nullptr && context.app->bots != nullptr) {
                    static_cast<void>(context.app->bots->save());
                }
            }
            if (typedId != 0 && !numeric) {
                mutedText("That is not an item ID");
            } else if (typedId != 0 && typedDefinition == nullptr) {
                mutedText("items.dat does not know item " + std::to_string(typedId));
            }
            ImGui::TreePop();
        }

        int range = bot.collectRangeTiles();
        ImGui::SetNextItemWidth(-1.0f);
        if (ImGui::SliderInt("##farm_collect_range", &range, 1, bot::BotConfig::kMaxCollectRangeTiles,
                             "Collect range  %d tiles")) {
            bot.setCollectRangeTiles(range);
        }
        if (ImGui::IsItemDeactivatedAfterEdit() && context.app != nullptr && context.app->bots != nullptr) {
            static_cast<void>(context.app->bots->save());
        }
        auto collect = bot.configSnapshot().autoFarm;
        auto farmConfig = bot.configSnapshot();
        if (toggleSwitch("farm_punch_only", "Punch / Break only", farmConfig.placeBreakPunchOnly)) {
            bot.updateConfig(farmConfig);
            if (context.app != nullptr && context.app->bots != nullptr) {
                static_cast<void>(context.app->bots->save());
            }
        }
        bool collectChanged = toggleSwitch("farm_collect", "Auto Collect", collect.autoCollect);
        collectChanged |= toggleSwitch("farm_ignore_gems", "Ignore Gems", collect.ignoreGems);
        collectChanged |= toggleSwitch("farm_ignore_essences", "Ignore Essences", collect.ignoreEssences);
        if (collectChanged) {
            bot.setAutoFarmSettings(collect);
            if (context.app != nullptr && context.app->bots != nullptr) {
                static_cast<void>(context.app->bots->save());
            }
        }

        if (twoColumns) ImGui::TableNextColumn();
        drawTiles();
        if (twoColumns) ImGui::EndTable();
        ImGui::Separator();

        // Keep the runtime value in sync during the drag and save on release.
        // The shared Tile pacer still applies to every action.
        if (ImGui::CollapsingHeader("Action timing")) {
            bool ended = false;
            const auto [savedPunch, savedPlace] = bot.placeBreakDelays();
            int punchMs = static_cast<int>(savedPunch);
            int placeMs = static_cast<int>(savedPlace);
            bool changed = delaySlider("pnb_punch_delay", "Break delay", punchMs, 10, 60000, 0.0f, &ended);
            bool committed = ended;
            setTooltip("Minimum wait after a punch. Main â†’ Intervals â†’ Tile also applies.");
            changed |= delaySlider("pnb_place_delay", "Place delay", placeMs, 10, 60000, 0.0f, &ended);
            committed |= ended;
            setTooltip("Minimum wait after placing a block. Main â†’ Intervals â†’ Tile also applies.");
            if (changed) {
                bot.setPlaceBreakDelays(static_cast<uint32_t>(punchMs), static_cast<uint32_t>(placeMs));
            }
            if (committed && context.app != nullptr && context.app->bots != nullptr) {
                static_cast<void>(context.app->bots->save());
            }
        }

        // Start/Stop. The task itself re-validates everything (the id, the bag,
        // a mask, a world); this only decides what the card can offer. The bag
        // check belongs here too: the typed id can outlive the blocks (they
        // were placed, dropped or traded), and a Start that cannot place
        // anything should say so instead of queueing a task that completes.
        const bool running =
            bot.automation() != nullptr && bot.automation()->hasTaskNamed("place-break");
        const bool configured = count > 0 && (farmConfig.placeBreakPunchOnly || isBlock);
        if (beginToolbarRow("pnb_actions")) {
            if (automationToggle("enable_pnb", running, configured,
                                 running ? "Stop Farm" : "Place and break the chosen block")) {
                pnbWasRunning_ = false;
                if (running) {
                    const core::Status stopped = bot.automation()->cancelTaskNamed("place-break");
                    pnbStatus_ = stopped.isOk() ? "Stopped" : stopped.error().toString();
                    pnbStatusKind_ = stopped.isOk() ? StatusKind::Idle : StatusKind::Error;
                } else if (!bot.hasWorld()) {
                    pnbStatus_ = "The bot needs to be in a world";
                    pnbStatusKind_ = StatusKind::Warning;
                } else {
                    // One task at a time: the last press wins. Starting the
                    // place-and-break stops a running farm instead of queueing
                    // this task behind it forever (the queue runs the front
                    // task, and a farm never finishes on its own).
                    if (bot.automation()->hasTaskNamed("auto-farm")) {
                        static_cast<void>(bot.automation()->cancelTaskNamed("auto-farm"));
                    }
                    if (bot.automation()->hasTaskNamed("auto-collect")) {
                        static_cast<void>(bot.automation()->cancelTaskNamed("auto-collect"));
                    }
                    // Commit the typed id before building the task. It is
                    // normally written when the field loses focus, but a Start
                    // pressed in the same gesture must not run the *previous*
                    // id from bots.json.
                    bot.setPlaceBreakItem(typedId);
                    if (context.app != nullptr && context.app->bots != nullptr) {
                        static_cast<void>(context.app->bots->save());
                    }
                    const auto built = zephyr::bot::PresetLibrary::build("place-break", bot);
                    if (!bot.automation()->idle()) {
                        pnbStatus_ = "Stop the current automation before starting Farm";
                        pnbStatusKind_ = StatusKind::Warning;
                    } else if (built.hasError()) {
                        pnbStatus_ = built.error().toString();
                        pnbStatusKind_ = StatusKind::Warning;
                    } else {
                        bot.stopWalk();
                        const core::Status queued =
                            bot.automation()->enqueue(built.value().front());
                        pnbStatus_ = queued.isOk() ? "starting" : queued.error().toString();
                        pnbStatusKind_ =
                            queued.isOk() ? StatusKind::Success : StatusKind::Error;
                        if (queued.isOk()) {
                            pnbStartPending_ = true;
                            pnbStartAt_ = ImGui::GetTime();
                            pnbStartsAtPress_ = bot.automation()->stats().started;
                        }
                    }
                }
            }
            if (!running && !configured) {
                if (count == 0) {
                    mutedText("Pick at least one tile");
                } else if (blocks.empty()) {
                    mutedText("The bag has no blocks");
                } else if (!isBlock) {
                    mutedText("Pick a block first");
                } else if (bagCount == 0) {
                    mutedText("The bag has none of that block");
                }
            }
            if (running) {
                mutedText(farmConfig.placeBreakPunchOnly ? "Breaking selected tiles" :
                          bagCount == 0 ? "Waiting for restock" : std::to_string(bagCount) + " left in the bag");
            }
        }
        endToolbarRow();
        // A queued task the manager refused (no world, the bag changed, a local
        // refusal in start()) disappears without ever showing as running; say
        // so instead of leaving "starting" on the card.
        if (pnbStartPending_) {
            if (bot.automation()->stats().started > pnbStartsAtPress_) {
                pnbStartPending_ = false;
            } else if (ImGui::GetTime() - pnbStartAt_ >= 1.0) {
                pnbStartPending_ = false;
                if (!running) {
                    const auto history = bot.automation()->history();
                    pnbStatus_ = !history.empty() && history.back().starts_with("could not start place-break:")
                                     ? history.back()
                                     : "The loop did not start; check the bot's System log";
                    pnbStatusKind_ = StatusKind::Warning;
                }
            }
        }
        // The loop ended on its own (bag spent, or no tile would take a
        // placement) without the user pressing anything: say why rather than
        // leaving "started" on the card forever. Checked before the stored
        // status so a self-completion cannot print both lines at once.
        if (!running && pnbWasRunning_) {
            if (isBlock && typedId != 0 && bagCount == 0 && count > 0) {
                // The requested end state: the loop spent every block it was
                // given, which is the one completion worth naming.
                coloredText("The loop finished: the bag has no block #" +
                                std::to_string(typedId) + " left",
                            StatusKind::Success);
            } else {
                coloredText("The loop finished", StatusKind::Idle);
            }
            pnbStatus_.clear();
            pnbStatusKind_ = StatusKind::Neutral;
        } else if (!running && !pnbStatus_.empty()) {
            coloredText(pnbStatus_, pnbStatusKind_);
        }
        pnbWasRunning_ = running;
    }
    endCard();
}

void BotDetailPanel::drawLogs(zephyr::bot::Bot& bot, PanelContext& context) {
    static const char* labels[] = {"All", "World", "Traffic"};
    const int clickedTab = drawTabRow("##botdetail_logtabs", nullptr, labels,
                                      IM_ARRAYSIZE(labels), logTab_, ImGui::GetFrameHeight());
    if (clickedTab >= 0) logTab_ = clickedTab;
    const int view = logTab_;
    const bool packetView = view == kTrafficLogs;
    const bool worldView = view == kWorldLogs;
    if (packetView) {
        bool capture = packetCaptureBotId_ == bot.id();
        if (ImGui::Checkbox("Capture packets", &capture)) {
            packetCaptureBotId_ = capture ? bot.id() : 0;
        }
        if (capture) bot.armPacketCapture(std::chrono::milliseconds(1500));
    }

    // Read the revision before copying. A write during the copy can cause one
    // extra refresh next frame, but it can never hide a newly appended record.
    const uint64_t revision = bot.logRevision(packetView);
    if (cachedLogBotId_ != bot.id() || cachedLogTab_ != view ||
        cachedLogRevision_ != revision) {
        cachedLogBotId_ = bot.id();
        cachedLogTab_ = view;
        cachedLogRevision_ = revision;
        auto& records = cachedLogRecords_;
        records.clear();
        if (packetView) {
            records = bot.packetRecords();
        } else {
            records = bot.gameLogRecords();
            if (!worldView) {
                const auto system = bot.logRecords();
                records.insert(records.end(), system.begin(), system.end());
                std::stable_sort(records.begin(), records.end(),
                                 [](const auto& a, const auto& b) { return a.time < b.time; });
            }
        }
    }
    const auto& records = cachedLogRecords_;
    const bool showSeverity = !packetView && !worldView;
    const auto matchesFilter = [&](const zephyr::bot::BotLogRecord& record) {
        return (!showSeverity || logSeverity_ == 0 ||
                static_cast<int>(record.level) == logSeverity_ - 1) &&
               (logFilter_.empty() ||
                game::colorStripped(record.message).find(logFilter_) != std::string::npos);
    };
    const auto logPrefix = [&](const zephyr::bot::BotLogRecord& record) -> std::string {
        if (worldView || record.worldMessage) return {};
        return formatLogClock(record.time) + " [" +
               (packetView ? "wire" : core::toString(record.level)) + "]";
    };

    if (packetView && ImGui::CollapsingHeader("Packet filters")) {
        auto filters = bot.config().packetLog;
        bool gatesChanged = ImGui::Checkbox("Variants", &filters.variantList);
        gatesChanged |= ImGui::Checkbox("Text", &filters.genericText);
        gatesChanged |= ImGui::Checkbox("Game messages", &filters.gameMessage);
        gatesChanged |= ImGui::Checkbox("Updates", &filters.updatePacket);
        gatesChanged |= ImGui::Checkbox("Tracking", &filters.trackPacket);
        if (gatesChanged) {
            // One door for the config write, and a narrow one: a filter change must
            // not reconfigure a running session the way updateConfig does.
            bot.setPacketLog(filters);
            if (context.app != nullptr && context.app->bots != nullptr) {
                static_cast<void>(context.app->bots->save());
            }
        }
    }

    // The text this view shows, filtered exactly the way it is drawn. Export and
    // Copy share one builder so "the lines you can see" means one thing.
    const auto visibleText = [&] {
        std::string text;
        for (const zephyr::bot::BotLogRecord& record : records) {
            if (!matchesFilter(record)) continue;
            if (const std::string prefix = logPrefix(record); !prefix.empty()) text += prefix + ' ';
            // The view draws `` `x `` as a colour, so the file gets the words
            // without the markup.
            text += game::colorStripped(record.message);
            text += '\n';
        }
        return text;
    };

    if (beginToolbarRow("bot_logs_toolbar")) {
        // Export replaces Clear/Copy/Auto scroll: a log is the thing a user sends
        // to somebody else, and a clipboard cannot survive a restart. The view
        // follows new lines on its own, so there is no switch to leave on.
        if (ImGui::Button("Export", ImVec2(76.0f, 0.0f))) {
            const std::string path = (*context.app).storage.path("logs/bot-export.txt");
            std::ofstream stream(path);
            if (stream) stream << visibleText();
            notify(stream ? "Exported to " + path : "Could not write " + path,
                   stream ? StatusKind::Success : StatusKind::Error);
        }
        setTooltip("Save the lines currently shown to logs/bot-export.txt");
        // No search on Traffic: every frame line is a hex dump and the packet
        // filters above are what narrow it down.
        if (!packetView) {
            if (showSeverity) {
                ImGui::SameLine();
                const char* kSeverities[] = {"All", "Trace", "Debug", "Info", "Warn", "Error", "Fatal"};
                ImGui::SetNextItemWidth(90.0f);
                ImGui::Combo("##bot_severity", &logSeverity_, kSeverities, 7);
            }
            ImGui::SameLine();
            searchInput("bot_logs_filter", logFilter_, "Search messages");
        }
    }
    endToolbarRow();

    // The count is the *visible* count. It used to be the raw ring size, so a
    // filter that matched nothing still read "120 line(s)" next to an empty
    // console, which is the kind of number that makes a user distrust the view.
    const size_t shown = static_cast<size_t>(std::ranges::count_if(records, matchesFilter));
    const char* singular = packetView ? "frame" : worldView ? "game message" : "line";
    const char* plural = packetView ? "frames" : worldView ? "game messages" : "lines";
    mutedText(shown == records.size()
                  ? countLabel(shown, singular, plural)
                  : std::to_string(shown) + " of " + countLabel(records.size(), singular, plural));
    ImGui::Separator();

    const Palette p = palette();
    ImGui::PushStyleColor(ImGuiCol_ChildBg,
                          ImVec4(p.editorBg.x, p.editorBg.y, p.editorBg.z, 1.0f));
    const float logHeight = packetView ? 0.0f : -ImGui::GetFrameHeightWithSpacing();
    if (ImGui::BeginChild("##botlog", ImVec2(0.0f, logHeight), ImGuiChildFlags_Borders)) {
        pushMono();
        const ImVec4 timeColor(p.editorGutter.x, p.editorGutter.y, p.editorGutter.z, 1.0f);
        for (const zephyr::bot::BotLogRecord& record : records) {
            if (!matchesFilter(record)) continue;

            StatusKind kind = StatusKind::Neutral;
            switch (record.level) {
            case core::LogLevel::Trace:
            case core::LogLevel::Debug:
                kind = StatusKind::Idle;
                break;
            case core::LogLevel::Info:
                kind = StatusKind::Neutral;
                break;
            case core::LogLevel::Warn:
                kind = StatusKind::Warning;
                break;
            case core::LogLevel::Error:
            case core::LogLevel::Fatal:
                kind = StatusKind::Error;
                break;
            default:
                break;
            }
            // Every wire line is written at one level, so the level says nothing
            // here. What a reader needs is which way the frame went, and the
            // marker at the front is the one place that fact lives.
            if (packetView && !record.message.empty()) {
                kind = record.message[0] == '>' ? StatusKind::Running : StatusKind::Neutral;
            }

            ImGui::PushID(&record);
            if (const std::string prefix = logPrefix(record); !prefix.empty()) {
                ImGui::TextColored(timeColor, "%s", prefix.c_str());
                ImGui::SameLine();
            }
            // The game's own colour codes in the game's own palette: a chat or
            // console line arrives as `` `4``-style markup, and drawing that as
            // text is how a banned notice ends up spelled with a backtick in it.
            growtopiaText(record.message, ImGui::GetColorU32(statusColor(kind)));
            ImGui::PopID();
        }
        popFont();
        // Follow new lines only while the view is already at the bottom, so
        // reading history is not fought by an incoming frame. There is no switch
        // any more, which is why the rule lives here rather than in a flag.
        if (ImGui::GetScrollY() >= ImGui::GetScrollMaxY() - 40.0f) {
            ImGui::SetScrollHereY(1.0f);
        }
    }
    ImGui::EndChild();
    ImGui::PopStyleColor();
    if (!packetView) drawSay("logs_say", bot);
}

void BotDetailPanel::drawSay(const char* id, zephyr::bot::Bot& bot) {
    ImGui::PushID(id);
    const ImGuiStyle& style = ImGui::GetStyle();
    const float sendWidth = ImGui::CalcTextSize("Send").x + style.FramePadding.x * 2.0f;
    const float width = std::max(1.0f, ImGui::GetContentRegionAvail().x - sendWidth - style.ItemSpacing.x);
    const bool enter = textField("message", sayText_, "Say...", ImGuiInputTextFlags_EnterReturnsTrue, width);
    ImGui::SameLine();
    const bool click = ImGui::Button("Send");
    if ((enter || click) && !sayText_.empty()) {
        const auto sent = bot.say(sayText_);
        sayStatus_ = sent.isOk() ? std::string{} : sent.error().message();
        if (sent.isOk()) sayText_.clear();
    }
    if (!sayStatus_.empty()) coloredText(sayStatus_, StatusKind::Warning);
    ImGui::PopID();
}

} // namespace zephyr::ui
