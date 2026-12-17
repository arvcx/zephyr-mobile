#include "UI/Panels/BotsPanel.hpp"
#include "UI/Panels/AccountFile.hpp"
#include "UI/Panels/BotStatusText.hpp"
#include "UI/Panels/BotDetailPanel.hpp"
#include "UI/Login/GrowIdGenerator.hpp"
#include "UI/UIAsync.hpp"
#include "UI/UITheme.hpp"
#include "UI/UIChrome.hpp"
#include "UI/UIWidgets.hpp"
#include "UI/UINotify.hpp"
#include "UI/PanelSettings.hpp"


#include <algorithm>
#include <charconv>
#include <chrono>
#include <cctype>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

#include <imgui.h>

#include "Bot/BotManager.hpp"
#include "Bot/GrowtopiaAuthenticator.hpp"
#include "Bot/TelemetryCollector.hpp"
#include "Bot/ProviderToken.hpp"
#include "Core/Application.hpp"
#include "Core/TaskManager.hpp"
#include "Game/Net/GrowtopiaLogin.hpp"
#include "UI/Components/DataTable.hpp"
#include "UI/UIIcons.hpp"

namespace zephyr::ui {

namespace {

/// Column indices into the bots table, shared by the sort below and the row
/// drawing. Kept as constants because a sort that disagrees with the cell order
/// sorts the wrong field, which is invisible until a user notices Id sorted by
/// name.
enum BotColumn {
    kColId = 0,
    kColName,
    kColPing,
    kColStatus,
    kColProxy,
    kColWorld,
    kColScript,
    kColTask,
    kColSpacer,
    kColActions,
};

/// What ImGui adds on top of a declared fixed column width. A column is never
/// narrower than its own cell padding plus its border, so each one comes out
/// about 11px wider than the number in the column list. Measured on this table
/// at a 930px window: 36 -> 47, 92 -> 103, 70 -> 81, 48 -> 59, 60 -> 71, 72 -> 83.
constexpr float kColumnOverhead = 11.0f;
/// What the table costs with every column shown. A split that leaves the list
/// narrower than this clips the last columns away, and they are not reachable by
/// scrolling (DataTable strips ScrollX on purpose, G-4/G-11), so below it the
/// create form goes under the list instead of beside it. Keep in step with the
/// widths in drawTable().
/// Width of the actions column. Four small buttons -- Start, Stop, Log and
/// Remove -- are its content, and a column too narrow for all four renders the
/// last one past the table's right edge, where ImGui hover-tests nothing. The
/// Remove button needs its own confirmation, so the buttons are also the reason
/// this column is the widest fixed one.
constexpr float kActionsWidth = 150.0f;

constexpr float kBotTableFullCost = (36.0f + 170.0f + 48.0f + 92.0f + 84.0f + 70.0f + 60.0f +
                                     72.0f + kActionsWidth) +
                                    9.0f * kColumnOverhead;
/// The table's column set never changes (see drawTable): changing it makes ImGui
/// reconcile the column IDs, and in this branch that reordered the last two.
/// Narrow windows shrink the widths instead, so the actions stay reachable.

/// Orders the rows for the column the shared table header is sorted by
/// (PRD G-5). The component owns *which* column; this owns what comparing two
/// rows means, because only here is it known that Ping sorts numerically and
/// State sorts by lifecycle position rather than alphabetically.
///
/// An unsorted column (`-1`) leaves the order alone. That matters: the snapshot
/// order is id order, which is what a user expects to see by default, and
/// re-sorting it by name just because a column is clickable would be noise.
void sortBots(std::vector<zephyr::bot::BotSnapshot>& rows, int column, bool ascending,
              const zephyr::bot::ProxyPool& pool) {
    if (column < 0 || column == kColActions || column == kColSpacer) {
        return;
    }
    // A string compare on a bot name is case insensitive: "alice" and "Alice"
    // next to each other is noise, and Growtopia names are mixed case.
    const auto byText = [ascending](const std::string& a, const std::string& b) {
        int result = 0;
        const int compared = _stricmp(a.c_str(), b.c_str());
        result = compared;
        return ascending ? result < 0 : result > 0;
    };
    std::stable_sort(rows.begin(), rows.end(), [&](const auto& a, const auto& b) {
        switch (column) {
        case kColId:
            return ascending ? a.id < b.id : a.id > b.id;
        case kColName:
            return byText(a.name, b.name);
        case kColStatus:
            // Lifecycle order, not the enum's numeric order: a user sorting by
            // status wants the broken ones together, and "Connecting" sorting
            // before "Disconnected" alphabetically is the wrong answer.
            return ascending ? static_cast<int>(a.state) < static_cast<int>(b.state)
                             : static_cast<int>(a.state) > static_cast<int>(b.state);
        case kColWorld:
            return byText(a.worldName, b.worldName);
        case kColPing:
            return ascending ? a.pingMs < b.pingMs : a.pingMs > b.pingMs;
        case kColScript:
            return byText(a.scriptName, b.scriptName);
        case kColProxy:
            return byText(zephyr::bot::toString(
                              zephyr::bot::resolveProxyStatus(a, pool).state),
                          zephyr::bot::toString(
                              zephyr::bot::resolveProxyStatus(b, pool).state));
        case kColTask:
            return byText(a.taskName, b.taskName);
        default:
            return false;
        }
    });
}

} // namespace

void BotsPanel::drawWorkspace(PanelContext& context, BotDetailPanel* detail) {
    beginPanelPage("bots_workspace");
    core::AppContext& app = *context.app;
    if (app.bots == nullptr) {
        emptyState("Bot manager unavailable");
        endPanelPage();
        return;
    }
    const auto all = app.bots->snapshots();
    std::erase_if(batchSelection_, [&](uint32_t id) {
        return std::none_of(all.begin(), all.end(),
                            [id](const auto& row) { return row.id == id; });
    });
    if (all.empty()) {
        context.selectedBotId = 0;
        filter_.clear();
    } else if (app.bots->find(context.selectedBotId) == nullptr) {
        context.selectedBotId = all.front().id;
    }
    const ImVec2 available = ImGui::GetContentRegionAvail();
    const float width = available.x;
    const float height = std::max(ImGui::GetFrameHeight(), available.y - 2.0f);
    const bool stacked = width < 650.0f;
    const size_t onlineCount = static_cast<size_t>(std::ranges::count_if(
        all, [](const auto& row) { return bot::isOnline(row.state); }));
    bool openAddBot = false;
    bool previewSettings = false;
    const auto previewPreset = [&](bot::BotSettingsPreset preset, std::string source,
                                   uint32_t sourceId) {
        settingsPreset_ = std::move(preset);
        settingsSource_ = std::move(source);
        settingsTargets_.clear();
        for (const auto& row : all) {
            if (row.id != sourceId && batchSelection_.contains(row.id)) {
                settingsTargets_.push_back(row.id);
            }
        }
        settingsGroups_.fill(true);
        previewSettings = true;
    };
    const auto sidebar = [&] {
        const float sidebarWidth = ImGui::GetContentRegionAvail().x;
        ImGui::PushStyleVar(ImGuiStyleVar_FramePadding,
                            ImVec2(ImGui::GetStyle().FramePadding.x,
                                   ImGui::GetStyle().FramePadding.y * 0.7f));
        const float addWidth = stacked ? std::min(space(35), sidebarWidth) : sidebarWidth;
        openAddBot = actionButton(icon::User, "Add bot", true, nullptr, 0, addWidth,
                                  ButtonVariant::Primary);
        searchInput("bots_filter", filter_, "Search bots");
        const auto matchesFilter = [&](const bot::BotSnapshot& row) {
            return filter_.empty() ||
                   (botDisplayName(row, context.hideJammerBotNames) + " " + row.worldName)
                       .find(filter_) != std::string::npos;
        };
        const bool hasMatches = std::ranges::any_of(all, matchesFilter);
        bool running = false;
        size_t completed = 0, total = 0, failed = 0;
        std::string current;
        {
            const std::lock_guard lock(reconnectBatch_->mutex);
            running = reconnectBatch_->running;
            completed = reconnectBatch_->completed;
            total = reconnectBatch_->total;
            failed = reconnectBatch_->failed;
            current = reconnectBatch_->current;
        }
        // Batch selection stays separate from the bot open in the detail pane.
        if (!batchSelection_.empty()) {
            if (actionButton("", "Import settings", true, nullptr, 1)) {
                std::string path;
                if (pickSettingsFile("Import bot settings", path)) {
                    const std::filesystem::path file(std::u8string_view(
                        reinterpret_cast<const char8_t*>(path.data()), path.size()));
                    std::error_code error;
                    const auto bytes = std::filesystem::file_size(file, error);
                    if (error || bytes > 1024 * 1024) {
                        notify("Cannot read bot settings or file exceeds 1 MB", StatusKind::Error);
                    } else {
                        std::ifstream input(file, std::ios::binary);
                        std::string text(static_cast<size_t>(bytes), '\0');
                        if (!input.read(text.data(), static_cast<std::streamsize>(text.size()))) {
                            notify("Cannot read bot settings", StatusKind::Error);
                        } else {
                            const auto json = core::JsonValue::parse(text);
                            if (json.hasError()) {
                                notify(json.error().toString(), StatusKind::Error);
                            } else {
                                auto preset = bot::BotSettingsPreset::fromJson(json.value());
                                if (preset.hasError()) notify(preset.error().toString(), StatusKind::Error);
                                else previewPreset(std::move(preset.value()), "JSON preset", 0);
                            }
                        }
                    }
                }
            }
            ImGui::BeginDisabled(running);
            if (ImGui::SmallButton("Clear selection")) {
                batchSelection_.clear();
            }
            ImGui::EndDisabled();
            ImGui::SameLine();
            mutedText(std::to_string(batchSelection_.size()) + " selected");
        } else {
            ImGui::BeginDisabled(!hasMatches);
            if (ImGui::SmallButton(filter_.empty() ? "Select all" : "Select matches")) {
                for (const auto& row : all) {
                    if (matchesFilter(row)) batchSelection_.insert(row.id);
                }
            }
            ImGui::EndDisabled();
            ImGui::SameLine();
            mutedText(std::to_string(onlineCount) + "/" + std::to_string(all.size()) + " online");
        }
        const bot::MonitorStatus monitor = bot::TelemetryCollector::instance().status();
        std::string official = monitor.officialStatus == "maintenance"
            ? "server maintenance"
            : monitor.officialStatus == "up" && monitor.officialPlayers > 0
                ? formatCount(static_cast<uint64_t>(monitor.officialPlayers)) + " online"
                : "unavailable";
        if (monitor.officialStatus != "unknown" && !monitor.officialFresh) {
            official += " (stale)";
        }
        mutedText("Growtopia official: " + official);
        // The batch action only exists while there is a selection to act on.
        if (!batchSelection_.empty()) {
            ImGui::BeginDisabled(running);
            if (ImGui::Button("Reconnect selected", ImVec2(-1, 0))) {
                std::vector<uint32_t> ids;
                for (const auto& row : all) if (batchSelection_.contains(row.id)) ids.push_back(row.id);
                auto progress = reconnectBatch_;
                {
                    const std::lock_guard lock(progress->mutex);
                    progress->running = true;
                    progress->completed = progress->failed = 0;
                    progress->total = ids.size();
                }
                const core::Status posted = app.tasks.submit([progress, bots = app.bots, ids, &app] {
                    for (uint32_t id : ids) {
                        if (app.shuttingDown.load()) break;
                        {
                            const std::lock_guard lock(progress->mutex);
                            progress->current = std::to_string(id);
                        }
                        const core::Status result = bots->reconnect(id);
                        const std::lock_guard lock(progress->mutex);
                        ++progress->completed;
                        if (!result.isOk()) ++progress->failed;
                    }
                    const std::lock_guard lock(progress->mutex);
                    progress->running = false;
                    progress->current.clear();
                });
                if (!posted.isOk()) {
                    const std::lock_guard lock(progress->mutex);
                    progress->running = false;
                }
            }
            ImGui::EndDisabled();

            const auto selectedActive = [&](const bot::BotSnapshot& row) {
                return batchSelection_.contains(row.id) && botIsBusy(row.state) &&
                       row.state != bot::BotState::Disconnecting;
            };
            if (actionButton(icon::Stop, "Stop selected",
                             !running && std::ranges::any_of(all, selectedActive),
                             "Disconnect selected bots and cancel their pending connections",
                             1, 0.0f, ButtonVariant::Secondary)) {
                std::size_t failedStops = 0;
                for (const auto& row : all) {
                    if (selectedActive(row) && !app.bots->stop(row.id).isOk()) {
                        ++failedStops;
                    }
                }
                if (failedStops != 0) {
                    notify("Could not stop " + std::to_string(failedStops) + " selected bot(s)",
                           StatusKind::Error);
                }
            }
        }
        ImGui::Separator();
        const float footerHeight = 2.0f * ImGui::GetFrameHeightWithSpacing() +
                                   ImGui::GetStyle().ItemSpacing.y + space(1);
        if (ImGui::BeginChild("##bot_rows", ImVec2(0, -footerHeight), ImGuiChildFlags_None,
                              ImGuiWindowFlags_NoBackground)) {
            for (const auto& row : all) {
                if (!matchesFilter(row)) continue;
                ImGui::PushID(static_cast<int>(row.id));
                bool checked = batchSelection_.contains(row.id);
                // Smaller checkbox for this dense sidebar. ImGui has no
                // SmallCheckbox member, so it comes from the theme's style var
                // (GrabPadding) like the other small controls.
                ImGui::PushStyleVar(ImGuiStyleVar_FramePadding, ImVec2(space(1), space(1) * 0.5f));
                const bool edited = ImGui::Checkbox("##batch", &checked);
                ImGui::PopStyleVar();
                if (edited) {
                    if (checked) batchSelection_.insert(row.id);
                    else batchSelection_.erase(row.id);
                }
                ImGui::SameLine();
                std::string name = botDisplayName(row, context.hideJammerBotNames);
                const bool banned = botIsBanned(row);
                if (banned) name += " (Banned)";
                const bool online = bot::isOnline(row.state);
                const bool editing = context.selectedBotId == row.id;
                if (editing) ImGui::PushStyleColor(ImGuiCol_Header, palette().accentSoft);
                if (online || banned) {
                    ImGui::PushStyleColor(ImGuiCol_Text, statusColor(
                        online ? StatusKind::Success : StatusKind::Error));
                }
                const float markerInset = editing ? space(2) : 0.0f;
                const float selectableWidth = std::max(0.0f, ImGui::GetContentRegionAvail().x - markerInset);
                const std::string visibleName = ellipsize(name, selectableWidth);
                if (ImGui::Selectable((visibleName + "###bot_name").c_str(), editing,
                                      0, ImVec2(0, ImGui::GetFrameHeight()))) {
                    context.selectedBotId = row.id;
                    if (!running && ImGui::GetIO().KeyCtrl) {
                        if (checked) batchSelection_.erase(row.id);
                        else batchSelection_.insert(row.id);
                    }
                }
                if (online || banned) ImGui::PopStyleColor();
                if (editing) {
                    ImGui::PopStyleColor();
                    const ImVec2 min = ImGui::GetItemRectMin();
                    const ImVec2 max = ImGui::GetItemRectMax();
                    const float markerWidth = std::max(2.0f, space(1) * 0.5f);
                    const float right = max.x - space(1);
                    ImGui::GetWindowDrawList()->AddRectFilled(
                        ImVec2(right - markerWidth, min.y + space(1)),
                        ImVec2(right, max.y - space(1)),
                        ImGui::GetColorU32(palette().accent), markerWidth * 0.5f);
                }
                if (ImGui::IsItemHovered() && !ImGui::IsPopupOpen(nullptr, ImGuiPopupFlags_AnyPopup)) {
                    std::string tooltip = editing ? "Editing " + name : name;
                    tooltip += "\n";
                    tooltip += bot::toString(row.state);
                    if (online && row.pingMs > 0) tooltip += "\n" + std::to_string(row.pingMs) + " ms";
                    const auto hold = loginHoldLabel(row);
                    if (!hold.empty()) tooltip += "\n" + hold;
                    setTooltip(tooltip);
                }
                if (ImGui::IsItemClicked(ImGuiMouseButton_Right)) {
                    context.selectedBotId = row.id;
                    ImGui::OpenPopup("##bot_menu");
                }
                if (ImGui::BeginPopup("##bot_menu", ImGuiWindowFlags_NoMove)) {
                    if (ImGui::MenuItem("Copy settings")) {
                        if (const auto* source = app.bots->find(row.id)) {
                            copiedSettings_ = bot::BotSettingsPreset::fromConfig(source->configSnapshot());
                            notify("Settings copied", StatusKind::Success);
                        }
                        ImGui::CloseCurrentPopup();
                    }
                    if (ImGui::MenuItem("Paste settings", nullptr, false, copiedSettings_.has_value())) {
                        const auto pasted = app.bots->applySettingsPreset(*copiedSettings_, {row.id});
                        notify(pasted.isOk() ? "Settings pasted" : pasted.error().toString(),
                               pasted.isOk() ? StatusKind::Success : StatusKind::Error);
                        ImGui::CloseCurrentPopup();
                    }
                    ImGui::Separator();
                    if (online) {
                        if (ImGui::MenuItem("Disconnect", nullptr, false, !running)) {
                            const auto status = app.bots->stop(row.id);
                            if (!status.isOk()) notify(status.error().toString(), StatusKind::Error);
                        }
                    } else if (!banned) {
                        const bool actEnabled = !botIsBusy(row.state) && !running;
                        if (ImGui::MenuItem("Connect", nullptr, false, actEnabled)) {
                            static_cast<void>(startBotAsync(app, row.id));
                            ImGui::CloseCurrentPopup();
                        }
                        if (ImGui::MenuItem("Reconnect", nullptr, false, actEnabled)) {
                            static_cast<void>(reconnectBotAsync(app, row.id));
                            ImGui::CloseCurrentPopup();
                        }
                    }
                    ImGui::EndPopup();
                }
                ImGui::PopID();
            }
            if (!hasMatches) mutedText("No matching bots", true);
        }
        ImGui::EndChild();
        ImGui::Separator();
        const float half = (ImGui::GetContentRegionAvail().x - ImGui::GetStyle().ItemSpacing.x) * 0.5f;
        if (actionButton("", "Start all", true, nullptr, 0, half)) {
            // The status is shown, not dropped: a refusal that only reached the
            // log is what made this button look dead.
            const core::Status started = startAllBotsAsync(app);
            if (!started.isOk()) notify(started.error().toString(), StatusKind::Error);
        }
        ImGui::SameLine();
        if (actionButton("", "Stop all", true, nullptr, 0, half)) {
            static_cast<void>(app.bots->stopAll());
        }
        const size_t deleteCount = batchSelection_.empty() ? (app.bots->find(context.selectedBotId) ? 1u : 0u)
                                                           : batchSelection_.size();
        if (actionButton(icon::Delete, deleteCount > 1 ? "Remove selected" : "Remove bot",
                         deleteCount > 0 && !running,
                         "Remove the selected bot(s) and clear their stored credentials", 1, 0.0f,
                         ButtonVariant::Quiet)) {
            pendingDeleteIds_.clear();
            if (batchSelection_.empty()) pendingDeleteIds_.push_back(context.selectedBotId);
            else pendingDeleteIds_.assign(batchSelection_.begin(), batchSelection_.end());
            confirmDeleteOpen_ = true;
        }
        ImGui::PopStyleVar();
    };
    const auto details = [&] { if (detail != nullptr) detail->draw(context, true); };
    if (all.empty()) {
        emptyState("No bots yet", {}, icon::Bots, "Add bot",
                   [&] { openAddBot = true; });
    } else if (!stacked) {
        const float sidebarWidth = std::clamp(width * 0.22f, space(30), space(48));
        if (ImGui::BeginChild("##bots_sidebar", ImVec2(sidebarWidth, height),
                              ImGuiChildFlags_Borders)) sidebar();
        ImGui::EndChild();
        ImGui::SameLine(0.0f, space(3));
        if (ImGui::BeginChild("##bots_details", ImVec2(0, height), ImGuiChildFlags_None,
                              ImGuiWindowFlags_NoBackground)) details();
        ImGui::EndChild();
    } else {
        const float sidebarMax = height * 0.6f;
        const float sidebarH = std::clamp(height * 0.42f, std::min(space(45), sidebarMax), sidebarMax);
        const float detailsH = std::max(ImGui::GetFrameHeight(),
                                        height - sidebarH - ImGui::GetStyle().ItemSpacing.y);
        if (ImGui::BeginChild("##bots_sidebar", ImVec2(0, sidebarH), ImGuiChildFlags_Borders)) sidebar();
        ImGui::EndChild();
        if (ImGui::BeginChild("##bots_details", ImVec2(0, detailsH),
                              ImGuiChildFlags_None, ImGuiWindowFlags_NoBackground)) details();
        ImGui::EndChild();
    }
    if (openAddBot) ImGui::OpenPopup("Add bot##add_bot_modal");
    if (previewSettings) ImGui::OpenPopup("Apply settings##bot_settings");
    drawSettingsPreview(context);
    const ImVec2 viewportSize = ImGui::GetMainViewport()->WorkSize;
    const float modalWidth = std::min(400.0f, viewportSize.x - space(4));
    ImGui::SetNextWindowSizeConstraints(ImVec2(modalWidth, 0),
                                        ImVec2(modalWidth, viewportSize.y - space(4)));
    ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(space(3), space(3)));
    if (ImGui::BeginPopupModal("Add bot##add_bot_modal", nullptr,
                               ImGuiWindowFlags_AlwaysAutoResize | ImGuiWindowFlags_NoMove)) {
        if (ImGui::BeginTabBar("##add_bot_modes")) {
            if (ImGui::BeginTabItem("Single bot")) {
                ImGui::Spacing();
                drawCreateForm(context);
                ImGui::EndTabItem();
            }
            if (ImGui::BeginTabItem("Bulk ltoken")) {
                ImGui::Spacing();
                drawBulkTokens(context);
                ImGui::EndTabItem();
            }
            ImGui::EndTabBar();
        }
        ImGui::Separator();
        const float closeWidth = space(20);
        ImGui::SetCursorPosX(ImGui::GetCursorPosX() +
                             std::max(0.0f, ImGui::GetContentRegionAvail().x - closeWidth));
        if (ImGui::Button("Close", ImVec2(closeWidth, 0))) {
            std::ranges::fill(bulkTokens_, '\0');
            resetGoogleSignIn();
            ImGui::CloseCurrentPopup();
        }
        ImGui::EndPopup();
    }
    ImGui::PopStyleVar();

    // Batch-delete confirmation, same two-press shape as proxy removal.
    if (confirmAction("bots_delete", confirmDeleteOpen_,
                     pendingDeleteIds_.size() == 1
                         ? std::string("Delete 1 bot?")
                         : std::string("Delete ") + std::to_string(pendingDeleteIds_.size()) + " bots?",
                     "Selected bot(s) will be removed and their stored credentials cleared. "
                     "This cannot be undone.",
                     "Delete")) {
        std::vector<uint32_t> ids = pendingDeleteIds_;
        bool anyFailed = false;
        for (uint32_t id : ids) {
            const core::Status status = app.bots->remove(id);
            if (!status.isOk()) {
                anyFailed = true;
                notify(std::string("Delete bot #") + std::to_string(id) + " failed: " +
                       std::string(status.error().message()),
                       StatusKind::Error);
            }
        }
        batchSelection_.clear();
        pendingDeleteIds_.clear();
        if (std::find(ids.begin(), ids.end(), context.selectedBotId) != ids.end()) context.selectedBotId = 0;
        if (!anyFailed) {
            notify(ids.size() == 1
                       ? std::string("Bot deleted.")
                       : std::string("Deleted ") + std::to_string(ids.size()) + " bots.",
                   StatusKind::Success);
        }
        // Persist so removals survive a restart.
        static_cast<void>(app.bots->save());
        static_cast<void>(app.saveAll());
    }

    endPanelPage();
}

void BotsPanel::draw(PanelContext& context, BotDetailPanel* detail) {
    drawWorkspace(context, detail);
}

void BotsPanel::drawSettingsPreview(PanelContext& context) {
    ImGui::SetNextWindowSizeConstraints(ImVec2(space(96), 0.0f),
        ImVec2(space(140), ImGui::GetMainViewport()->WorkSize.y - space(6)));
    if (!ImGui::BeginPopupModal("Apply settings##bot_settings", nullptr,
                                ImGuiWindowFlags_AlwaysAutoResize | ImGuiWindowFlags_NoMove)) return;

    mutedText("From " + settingsSource_, true);
    auto selected = settingsPreset_;
    const auto onOff = [](bool enabled) { return enabled ? "On" : "Off"; };
    const auto toggleField = [&](const char* label, size_t index, std::optional<bool>& value) {
        if (!value) return;
        const std::string text = std::string(label) + "  " + onOff(*value);
        ImGui::Checkbox(text.c_str(), &settingsGroups_[index]);
        if (!settingsGroups_[index]) value.reset();
    };
    if (selected.collect) {
        const auto& collect = *selected.collect;
        const std::string text = std::string("AutoCollect  ") + onOff(collect.settings.autoCollect);
        ImGui::Checkbox(text.c_str(), &settingsGroups_[0]);
        mutedText(std::to_string(collect.radius) + " tiles, " +
                  std::to_string(collect.settings.itemBlacklist.size()) + " blocked items", true);
        if (!settingsGroups_[0]) selected.collect.reset();
    }
    toggleField("Auto Tutorial", 1, selected.tutorial);
    toggleField("Auto-enter portals", 2, selected.enterPortals);
    toggleField("Auto-accept lock access", 3, selected.acceptLockAccess);
    if (selected.pacing) {
        ImGui::Checkbox("Action pacing and Place & Break", &settingsGroups_[4]);
        const auto& pacing = *selected.pacing;
        mutedText("Punch " + std::to_string(pacing.punchMs) + " ms, place " +
                  std::to_string(pacing.placeMs) + " ms");
        if (!settingsGroups_[4]) selected.pacing.reset();
    }

    const auto proposed = selected.toJson();
    ImGui::SeparatorText("Selected bots");
    bool allAvailable = true;
    for (const uint32_t id : settingsTargets_) {
        const auto* target = context.app->bots->find(id);
        if (target == nullptr) {
            coloredText("A selected bot is no longer available", StatusKind::Error);
            allAvailable = false;
            continue;
        }
        const auto before = bot::BotSettingsPreset::fromConfig(target->configSnapshot()).toJson();
        size_t changed = 0;
        for (const auto& [key, value] : proposed.asObject()) {
            if (key != "version" && before[key].dump(0) != value.dump(0)) ++changed;
        }
        propertyRow(botDisplayName(target->snapshot(), context.hideJammerBotNames), changed == 0
            ? "No changes" : countLabel(changed, "group") + " to update");
    }
    if (actionButton("", "Apply", allAvailable && !selected.empty() && !settingsTargets_.empty(),
                     nullptr, 0, 0.0f, ButtonVariant::Primary)) {
        const auto status = context.app->bots->applySettingsPreset(selected, settingsTargets_);
        notify(status.isOk() ? "Bot settings applied" : status.error().toString(),
               status.isOk() ? StatusKind::Success : StatusKind::Error);
        if (status.isOk()) ImGui::CloseCurrentPopup();
    }
    ImGui::SameLine();
    if (ImGui::Button("Cancel")) ImGui::CloseCurrentPopup();
    ImGui::EndPopup();
}

void BotsPanel::drawBulkTokens(PanelContext& context) {
    coloredText("One token per line. Mixed formats accepted.", StatusKind::Idle, true);
    const bool changed = ImGui::InputTextMultiline(
        "##bulk_ltokens", bulkTokens_.data(), bulkTokens_.size(),
        ImVec2(-1, ImGui::GetTextLineHeightWithSpacing() * 8),
        ImGuiInputTextFlags_NoUndoRedo | ImGuiInputTextFlags_CallbackResize,
        [](ImGuiInputTextCallbackData* data) {
            auto& buffer = *static_cast<std::vector<char>*>(data->UserData);
            buffer.resize(static_cast<size_t>(data->BufSize));
            data->Buf = buffer.data();
            return 0;
        },
        &bulkTokens_);
    if (changed) {
        const auto preview = parseBulkTokens(bulkTokens_.data());
        bulkPreview_ = std::to_string(preview.accounts.size()) + " recognized";
        if (!preview.rejectedLines.empty()) {
            bulkPreview_ += " · Check lines ";
            const size_t shown = std::min(preview.rejectedLines.size(), size_t{5});
            for (size_t i = 0; i < shown; ++i) {
                if (i != 0) bulkPreview_ += ", ";
                bulkPreview_ += std::to_string(preview.rejectedLines[i]);
            }
            if (shown < preview.rejectedLines.size()) bulkPreview_ += ", …";
        }
    }
    if (!bulkPreview_.empty()) mutedText(bulkPreview_, true);
    const bool import = actionButton("", "Import bots", bulkTokens_.front() != '\0', nullptr, 0,
                                     ImGui::GetContentRegionAvail().x, ButtonVariant::Primary);
    if (!import) return;

    auto& bots = *context.app->bots;
    const AccountFile parsed = parseBulkTokens(bulkTokens_.data());
    const auto foldName = [](std::string name) {
        std::transform(name.begin(), name.end(), name.begin(), [](unsigned char ch) {
            return static_cast<char>(std::tolower(ch));
        });
        return name;
    };
    std::unordered_set<std::string> taken;
    constexpr std::string_view tokenKeyPrefix = "ltoken.bot.";
    for (const auto* bot : bots.all()) {
        const auto config = bot->configSnapshot();
        taken.insert(foldName(config.name));
        taken.insert(foldName(config.username));
        std::string_view key = config.ltokenKey;
        if (key.starts_with(tokenKeyPrefix)) {
            key.remove_prefix(tokenKeyPrefix.size());
            taken.insert(foldName(std::string(key)));
        }
    }
    std::unordered_set<std::string_view> importedTokens;
    std::string firstError;
    size_t added = 0;
    size_t next = 1;
    for (const auto& account : parsed.accounts) {
        if (importedTokens.contains(account.ltoken)) continue;
        std::string name = account.name;
        if (name.empty()) {
            do {
                name = "token_bot" + std::to_string(next++);
            } while (taken.contains(name));
        }
        const auto key = foldName(name);
        if (taken.contains(key)) continue;

        bot::BotConfig config;
        config.name = name;
        const auto result = bots.createFromToken(name, account.ltoken, config);
        if (result.hasError()) {
            const auto& error = result.error();
            if (firstError.empty()) firstError = error.message();
            if (error.code() == core::ErrorCode::LICENSE_BOT_LIMIT_EXCEEDED ||
                error.code() == core::ErrorCode::PROXY_LIMIT_EXCEEDED) break;
            continue;
        }
        taken.insert(key);
        importedTokens.insert(account.ltoken);
        if (added++ == 0) context.selectedBotId = result.value();
    }

    const size_t skipped = parsed.accounts.size() + parsed.rejectedLines.size() - added;
    std::string summary = "Imported " + std::to_string(added) + " · " +
                          std::to_string(skipped) + " skipped";
    if (!firstError.empty()) summary += ". " + firstError;
    if (added != 0) {
        std::ranges::fill(bulkTokens_, '\0');
        bulkPreview_.clear();
        if (!bots.save().isOk()) {
            notify(summary + ". Could not save the fleet.", StatusKind::Error);
            return;
        }
    }
    notify(summary, skipped == 0 && added != 0 ? StatusKind::Success : StatusKind::Warning);
}

void BotsPanel::drawCreateForm(PanelContext& context) {
    core::AppContext& app = *context.app;
    if (!settingsSeeded_) {
        // The two choices this form makes that outlive the form: whether the
        // password is remembered, and whether the sign-in fetch skips the
        // proxy. Read once, so a value the file holds is the value the form
        // opens with.
        rememberCredentials_ = configBool(app, "bots.remember_credentials", rememberCredentials_);
        googleUseDirect_ = configBool(app, "proxy.force_direct", googleUseDirect_);
        settingsSeeded_ = true;
    }
    constexpr const char* kLoginModes[] = {"Grow ID + password", "Google", "ltoken"};
    ImGui::PushItemWidth(-1.0f);
    if (ImGui::BeginCombo("##login_method", kLoginModes[loginMode_])) {
        for (int i = 0; i < IM_ARRAYSIZE(kLoginModes); ++i) {
            const bool selected = loginMode_ == i;
            if (ImGui::Selectable(kLoginModes[i], selected)) {
                loginMode_ = i;
                resetGoogleSignIn();
            }
            if (selected) {
                ImGui::SetItemDefaultFocus();
            }
        }
        ImGui::EndCombo();
    }

    const bool legacyMode = loginMode_ == static_cast<int>(LoginMode::Legacy);
    const bool browserMode = loginMode_ == static_cast<int>(LoginMode::Google);
    if (legacyMode) {
        textField("growid", username_, "Grow ID");
        const auto& style = ImGui::GetStyle();
        const float revealWidth = std::max(ImGui::CalcTextSize("Show").x,
                                           ImGui::CalcTextSize("Hide").x) +
                                  style.FramePadding.x * 2.0f;
        const float passwordWidth = std::max(1.0f, ImGui::GetContentRegionAvail().x -
                                                       revealWidth - style.ItemSpacing.x);
        textField("password", password_, "Password",
                  showPassword_ ? 0 : ImGuiInputTextFlags_Password, passwordWidth);
        ImGui::SameLine();
        if (ImGui::Button(showPassword_ ? "Hide" : "Show", ImVec2(revealWidth, 0))) {
            showPassword_ = !showPassword_;
        }
    } else if (browserMode) {
        textField("google_email", googleEmail_, "Google email (optional)");
        textField("growid_google", username_, "Grow ID (optional)");
    } else {
        textField("manual_ltoken", manualLtoken_, "Paste ltoken");
        textField("growid_token", username_, "Grow ID (optional)");
    }

    if (ImGui::CollapsingHeader("Advanced")) {
        constexpr const char* platforms[] = {"Platform (auto)", "Windows", "Android", "iOS", "macOS"};
        ImGui::Combo("##client_platform", &clientPlatform_, platforms, IM_ARRAYSIZE(platforms));
        textField("client_protocol", clientProtocol_, "Protocol (auto)",
                  ImGuiInputTextFlags_CharsDecimal);
        textField("client_mac", clientMac_, "MAC (auto)");
        textField("client_rid", clientRid_, "RID (auto)");
        textField("client_wk", clientWk_, "WK (auto)");
        if (!legacyMode && !browserMode &&
            (bot::looksLikeProviderToken(manualLtoken_) ||
             std::count(manualLtoken_.begin(), manualLtoken_.end(), '|') >= 3)) {
            coloredText("Imported token identity takes priority.", StatusKind::Idle, true);
        }
    }
    if (ImGui::CollapsingHeader("Connection & proxy")) {
        // The display name is optional and `BotManager::create` already falls
        // back to the grow id when it is empty, so it only earns a field for
        // the handful of people who run two accounts off one grow id.
        textField("name", name_, "Display name (optional)");
        textField("world", world_, "World");
        textField("server", serverOverride_, "Server override");

        // Per-bot proxy. Both halves of the game traffic and of the web login
        // go through it, so this is what "one bot, one address" means here.
        ImGui::SeparatorText("Proxy");
        textField("proxyHost", proxyHost_, "SOCKS5 host (blank = auto)");
        ImGui::SetNextItemWidth(-1.0f);
        char portBuffer[16] = {};
        std::snprintf(portBuffer, sizeof(portBuffer), "%u",
                      static_cast<unsigned>(proxyPort_));
        if (ImGui::InputText("##proxyPort", portBuffer, sizeof(portBuffer), ImGuiInputTextFlags_EnterReturnsTrue)) {
            proxyPort_ = static_cast<uint16_t>(std::strtoul(portBuffer, nullptr, 10));
        }
        textField("proxyUser", proxyUser_, "Proxy user (optional)");
        passwordField("proxyPass", proxyPass_, "Proxy password (optional)");
        if (browserMode &&
            toggleSwitch("google_use_direct", "Bypass proxy for Google sign-in", googleUseDirect_)) {
            persistBool(app, "proxy.force_direct", googleUseDirect_);
        }

        if (!proxyHost_.empty() && ImGui::Button("Test proxy")) {
            startProxyProbe(app);
        }
        {
            const auto [ok, detail] = proxyProbeResult();
            if (detail.empty()) {
                // Nothing to say until a probe has run.
            } else if (ok) {
                coloredText(detail, StatusKind::Success);
            } else {
                // Fail-closed is the point of the check, so an unusable proxy is
                // reported as an error rather than a warning: creating the bot
                // anyway would make it connect from the real address.
                coloredText(detail, StatusKind::Error);
            }
        }
    }
    ImGui::PopItemWidth();

    if (toggleSwitch("remember_credentials", "Remember credentials", rememberCredentials_)) {
        persistBool(app, "bots.remember_credentials", rememberCredentials_);
    }

    // The Google pane and its state only matter in Google mode, but the object
    // is kept anyway so a finished sign-in is not lost when the user clicks away
    // to another mode and back. The WebView2 pane runs when the Runtime is
    // installed; otherwise a spawned Chromium drives the same flow through its
    // debugger, so a VPS without WebView2 is not a dead end.
    SignInBackend* backend = ensureSignIn();
    if (browserMode) {
        // The worker that fetched the dashboard URL has finished: start the pane,
        // typing the email and password the user entered above.
        std::string url;
        {
            const std::lock_guard lock(googleUrlMutex_);
            if (!pendingGoogleUrl_.empty()) {
                url = pendingGoogleUrl_;
                pendingGoogleUrl_.clear();
            }
        }
        if (!url.empty()) {
            {
                // The fetch is done and the pane is taking over, so the "asking
                // the server where sign-in starts" line has to go: it stayed on
                // the form for the rest of the session otherwise, saying nothing
                // was happening while the browser was right there.
                const std::lock_guard lock(googleUrlMutex_);
                signInStatus_.clear();
            }
            // The name handed to the creation form. A typed Grow ID is used as
            // it is: for an email with no Growtopia account yet, the Grow ID this
            // bot will use *is* the name to create, so asking for it twice would
            // ask for the same string. A blank field used to leave the form to the
            // user, which parks a finished Google sign-in on an empty Growtopia
            // form; a random name is generated instead, and the bot this
            // sign-in creates is named it (see `googleAccountName_`).
            const bool generatedName = username_.empty();
            googleAccountName_ = generatedName ? generateGrowId() : username_;
            if (generatedName) {
                // A bot's ltoken and password keys are derived from its name, and
                // `performCreate` stores the captured token under that key before
                // it calls `create` -- which is where a duplicate is refused. So a
                // name already in the table would overwrite that bot's token and
                // then fail to create anything. Draw again if the name is taken locally.
                for (int attempt = 0;
                     attempt < 8 && app.bots != nullptr &&
                     app.bots->find(googleAccountName_) != nullptr;
                     ++attempt) {
                    googleAccountName_ = generateGrowId();
                }
                LUM_INFO("ui.bots",
                         "[google] no Grow ID typed; the creation form will be given %s",
                         googleAccountName_.c_str());
            }
            googleAttemptActive_ = backend->start(url, googleEmail_, googleAccountName_);
            if (!googleAttemptActive_) {
                const std::lock_guard lock(googleUrlMutex_);
                signInStatus_ = "Could not start a new browser sign-in. Try again after the old window closes.";
            }
        }
    }
    const auto signIn = browserMode && googleAttemptActive_ ? backend->result() : GoogleSignInResult{};
    if (signIn.state == GoogleSignInState::Success && !signIn.ltoken.empty()) {
        googleAttemptActive_ = false;
        pendingGoogleToken_ = signIn.ltoken;
        googleAccountName_ = signIn.accountName;
        {
            const std::lock_guard lock(googleUrlMutex_);
            signInStatus_.clear();
        }
        performCreate(app, context);
    }

    if (browserMode) {
        std::string status;
        bool fetching;
        {
            const std::lock_guard lock(googleUrlMutex_);
            status = signInStatus_;
            fetching = googleUrlPending_;
        }
        if (signIn.state == GoogleSignInState::Running) {
            actionButton("", "Finish sign-in in your browser", false, nullptr, 0,
                         ImGui::GetContentRegionAvail().x, ButtonVariant::Primary);
        } else {
            const bool canRetryCreate = !pendingGoogleToken_.empty();
            const char* signInLabel = fetching ? "Opening Google sign-in..." : "Sign in with Google";
            if (actionButton("", signInLabel, !fetching, nullptr, 0,
                             ImGui::GetContentRegionAvail().x,
                             canRetryCreate ? ButtonVariant::Secondary : ButtonVariant::Primary)) {
                resetGoogleSignIn();
                startGoogleSignIn(app);
            }
            if (!fetching && !status.empty()) {
                coloredText(status, StatusKind::Warning, true);
            }
            if (signIn.state == GoogleSignInState::Failed && !signIn.detail.empty()) {
                coloredText(signIn.detail, StatusKind::Warning, true);
                // Once per failure, not once per frame: this used to notify on
                // every frame the failure stood, so one closed window produced a
                // wall of identical toasts.
                if (googleReportedFailure_ != signIn.detail) {
                    googleReportedFailure_ = signIn.detail;
                    notify(signIn.cancelled ? "Google sign-in cancelled"
                                            : "Google sign-in failed: " + signIn.detail,
                           signIn.cancelled ? StatusKind::Warning : StatusKind::Error);
                }
            }
        }
    }

    const bool haveCredentials = legacyMode ? !username_.empty() && !password_.empty()
                                : browserMode ? !pendingGoogleToken_.empty()
                                              : !manualLtoken_.empty();
    if ((!browserMode || haveCredentials) &&
        actionButton("", browserMode ? "Retry creating bot" : "Create bot", haveCredentials,
                     nullptr, 0, ImGui::GetContentRegionAvail().x, ButtonVariant::Primary)) {
        createError_.clear();
        performCreate(app, context);
    }

    // The last create failure stays under the button until the next attempt, so
    // it is readable on a form a user may have scrolled away from the toast.
    if (!createError_.empty()) {
        coloredText(createError_, StatusKind::Error, true);
    }
}

core::Status BotsPanel::performCreate(core::AppContext& app, PanelContext& context) {
    zephyr::bot::BotConfig config;
    if (!readClientOverrides(config)) {
        return core::Error(core::ErrorCode::INVALID_ARGUMENT, createError_);
    }
    // A bot needs a name and a key for its stored token. In Google and Token
    // modes the Grow ID is optional, so when it is blank the account email is
    // used (Google) or a generic name is derived from the token's key. The email
    // is unique per account, which is what the name and the token key need.
    std::string effectiveUser = username_;
    if (effectiveUser.empty()) {
        if (loginMode_ == static_cast<int>(LoginMode::Google)) {
            // The name the pane created is the account's GrowID, so the bot takes
            // it. Then the email, when one was typed: a sign-in done entirely
            // inside the pane (2FA, an account chooser) never needs it, so a
            // generated label is the last fallback rather than a refusal to create
            // the bot the pane just earned.
            if (!googleAccountName_.empty()) {
                effectiveUser = googleAccountName_;
            } else if (!googleEmail_.empty()) {
                effectiveUser = googleEmail_;
            } else {
                effectiveUser = app.bots->uniqueTokenBotName();
            }
        } else if (loginMode_ == static_cast<int>(LoginMode::Token)) {
            // "token_bot", then "token_bot2", ... so a second unnamed token bot
            // cannot take the first one's name — or its credential key.
            effectiveUser = app.bots->uniqueTokenBotName();
        }
    }

    config.name = name_.empty() ? effectiveUser : name_;
    config.username = effectiveUser;
    config.password = password_;
    config.world = world_;
    config.serverOverride = serverOverride_;
    config.credentialKey = "bot." + effectiveUser;
    config.proxyHost = proxyHost_;
    config.proxyPort = proxyPort_;
    config.proxyUser = proxyUser_;
    config.proxyPassword = proxyPass_;
    const bool google = loginMode_ == static_cast<int>(LoginMode::Google);
    // A manually pasted token is stored the same way.
    if (loginMode_ == static_cast<int>(LoginMode::Token) && !manualLtoken_.empty()) {
        const std::string key = "ltoken.bot." + effectiveUser;
        const core::Status stored = app.secrets.store(key, manualLtoken_);
        if (stored.isOk()) {
            config.ltokenKey = key;
        } else {
            const std::string message = "could not store the token: " + stored.error().toString();
            coloredText(message, StatusKind::Warning);
            notify(message, StatusKind::Error);
        }
    }

    if (rememberCredentials_ && !username_.empty() && !password_.empty()) {
        const core::Status stored = app.secrets.store(config.credentialKey, password_);
        if (!stored.isOk()) {
            const std::string message = "credential store failed: " + stored.error().toString();
            coloredText(message, StatusKind::Warning);
            notify(message, StatusKind::Error);
        }
    }
    // The proxy password gets its own key rather than sharing the credential one,
    // so the two can be rotated independently and a proxy change does not
    // overwrite the grow id password.
    if (rememberCredentials_ && !proxyHost_.empty() && !proxyPass_.empty()) {
        const core::Status stored = app.secrets.store("proxy." + config.credentialKey, proxyPass_);
        if (!stored.isOk()) {
            const std::string message = "proxy password store failed: " + stored.error().toString();
            coloredText(message, StatusKind::Warning);
            notify(message, StatusKind::Error);
        }
    }

    const core::Result<uint32_t> id = google ? app.bots->createFromToken(effectiveUser, pendingGoogleToken_, config) :
        app.bots->create(config);
    if (id.hasError()) {
        // A bot that cannot be created says so on the form, where the field the
        // user just filled in is, and in a toast, for the case where they have
        // scrolled the form away. The inline line persists (createError_) rather
        // than flashing for one frame.
        createError_ = id.error().toString();
        notify(createError_,
               id.error().code() == core::ErrorCode::LICENSE_BOT_LIMIT_EXCEEDED
                   ? StatusKind::Warning
                   : StatusKind::Error);
        return id.error();
    }
    createError_.clear();
    context.selectedBotId = id.value();
    // create() only registers the bot in memory; persist at once so a new bot
    // survives a restart without a manual save anywhere (there is none).
    static_cast<void>(app.bots->save());
    notify("Created bot " + config.name, StatusKind::Success);
    name_.clear();
    username_.clear();
    password_.clear();
    serverOverride_.clear();
    clientProtocol_.clear();
    clientMac_.clear();
    clientRid_.clear();
    clientWk_.clear();
    clientPlatform_ = 0;
    proxyHost_.clear();
    proxyUser_.clear();
    proxyPass_.clear();
    proxyPort_ = 0;
    {
        // The probe worker writes both of these under probeMutex_ (see
        // proxyProbeResult()); clearing them unlocked raced it.
        const std::lock_guard lock(probeMutex_);
        proxyProbeDetail_.clear();
        proxyProbePending_ = false;
    }
    // The credentials of the just-created bot leave the form: a password shown
    // after it was already consumed is a leak waiting for a screenshot.
    googleEmail_.clear();
    googleAccountName_.clear();
    manualLtoken_.clear();
    pendingGoogleToken_.clear();
    googleAttemptActive_ = false;
    {
        const std::lock_guard lock(googleUrlMutex_);
        signInStatus_.clear();
    }
    return core::Status::ok();
}

bool BotsPanel::readClientOverrides(bot::BotConfig& config) {
    if (!clientProtocol_.empty()) {
        const auto* last = clientProtocol_.data() + clientProtocol_.size();
        int32_t protocol = 0;
        const auto [end, error] = std::from_chars(clientProtocol_.data(), last, protocol);
        if (error != std::errc{} || end != last || protocol <= 0) {
            createError_ = "Protocol must be a positive integer.";
            return false;
        }
        config.clientProtocol = static_cast<uint32_t>(protocol);
    }
    const auto isHex32 = [](std::string_view value) {
        return value.size() == 32 && std::ranges::all_of(value, [](unsigned char c) {
            return std::isxdigit(c) != 0;
        });
    };
    if (!clientMac_.empty()) {
        if (clientMac_.size() != 17) {
            createError_ = "MAC must use the XX:XX:XX:XX:XX:XX format.";
            return false;
        }
        for (size_t i = 0; i < clientMac_.size(); ++i) {
            const auto c = static_cast<unsigned char>(clientMac_[i]);
            if ((i % 3 == 2) ? c != ':' : std::isxdigit(c) == 0) {
                createError_ = "MAC must use the XX:XX:XX:XX:XX:XX format.";
                return false;
            }
        }
    }
    if (!clientRid_.empty() && !isHex32(clientRid_)) {
        createError_ = "RID must contain 32 hexadecimal characters.";
        return false;
    }
    if (!clientWk_.empty() && clientWk_ != "NONE0" && !isHex32(clientWk_)) {
        createError_ = "WK must contain 32 hexadecimal characters or be NONE0.";
        return false;
    }
    config.clientMac = clientMac_;
    config.clientRid = clientRid_;
    config.clientWk = clientWk_;
    config.clientPlatform = static_cast<bot::ClientPlatform>(clientPlatform_);
    return true;
}

/// Asks the task pool whether the proxy can carry ENet.
///
/// Deliberately not inline: the handshake is a TCP round trip plus a DNS
/// resolve, and doing it in the draw call would stall the frame for as long as
/// the proxy takes to answer or time out. The result is handed back through the
/// bus, which is what the frame loop already services.
void BotsPanel::startProxyProbe(core::AppContext& app) {
    net::Socks5Options options;
    options.host = proxyHost_;
    options.port = proxyPort_;
    options.username = proxyUser_;
    options.password = proxyPass_;
    // Bounded: a probe that waits on an unreachable proxy must not leave the
    // button spinning for the default connect timeout.
    options.timeoutMs = 3000;

    {
        const std::lock_guard lock(probeMutex_);
        proxyProbePending_ = true;
        proxyProbeOk_ = false;
        proxyProbeDetail_.clear();
    }

    const core::Status scheduled = app.tasks.submit([this, options] {
        const net::ProxyProbeResult probe = net::probeProxyUdp(options);
        const std::lock_guard lock(probeMutex_);
        proxyProbeOk_ = probe.usableForEnet();
        proxyProbeDetail_ =
            probe.usableForEnet()
                ? std::string("Proxy is ") + net::toString(probe.capability) + '.'
                : "Proxy cannot carry the game connection: " + probe.detail;
        proxyProbePending_ = false;
    });
    if (!scheduled.isOk()) {
        const std::lock_guard lock(probeMutex_);
        proxyProbePending_ = false;
        proxyProbeDetail_ = "could not schedule the probe: " + scheduled.error().toString();
    }
}

std::pair<bool, std::string> BotsPanel::proxyProbeResult() const {
    const std::lock_guard lock(probeMutex_);
    return {proxyProbeOk_, proxyProbeDetail_};
}

SignInBackend* BotsPanel::ensureSignIn() {
    if (signInBackend_ != nullptr) {
        return signInBackend_.get();
    }
    if (webView2RuntimePresent()) {
        signInBackend_ = std::make_unique<GoogleSignIn>();
        LUM_INFO("ui.bots", "[google] WebView2 Runtime present; using the embedded pane");
    } else {
        signInBackend_ = std::make_unique<BrowserSignIn>();
        LUM_INFO("ui.bots", "[google] no WebView2 Runtime; falling back to a spawned Chromium");
    }
    return signInBackend_.get();
}

void BotsPanel::resetGoogleSignIn() {
    if (googleAttemptActive_ && signInBackend_) signInBackend_->cancel();
    googleAttemptActive_ = false;
    googleAccountName_.clear();
    pendingGoogleToken_.clear();
    googleReportedFailure_.clear();
    const std::lock_guard lock(googleUrlMutex_);
    ++googleUrlRequest_;
    googleUrlPending_ = false;
    pendingGoogleUrl_.clear();
    signInStatus_.clear();
}

/// Fetches the dashboard's Google entry URL on the task pool.
///
/// The URL is live server data wrapped in the dashboard HTML, so it costs one
/// server_data round trip and one dashboard POST -- seconds on a bad link, which
/// is exactly why this is not done in the draw call. The result lands in a
/// mutex-protected slot; the next frame picks it up and opens the browser pane.
///
/// The fetch goes through the proxy pool's first entry when one is configured.
/// The dashboard soft-limits an IP that has been logging in a lot ("Please try
/// login again."), and a fetcher from the real address is exactly that address;
/// routing through a pool proxy is what lets the Google pane open for a user
/// whose own IP is in the cooldown. With no pool it falls back to direct, which
/// is the previous behaviour.
void BotsPanel::startGoogleSignIn(core::AppContext& app) {
    bot::BotConfig config;
    if (!readClientOverrides(config)) return;
    createError_.clear();
    auto client = game::growtopiaConstants();
    if (config.clientProtocol != 0) client.protocol = config.clientProtocol;
    if (const auto id = bot::clientPlatformId(config.clientPlatform); !id.empty()) {
        client.webPlatformIds = id;
    }
    // Resolve the proxy on the UI thread, before scheduling: the pool and the
    // secret store are not touched from the worker. Precedence is deliberate and
    // matches what the user sees on the form: the per-bot proxy typed into this
    // Add-bot form wins, then the proxy pool's first entry, then direct.
    std::optional<net::Socks5Options> proxy;
    const char* proxySource = "direct";
    if (googleUseDirect_) {
        proxySource = "direct (forced)";
    } else if (!proxyHost_.empty() && proxyPort_ != 0) {
        net::Socks5Options options;
        options.host = proxyHost_;
        options.port = proxyPort_;
        options.username = proxyUser_;
        options.password = proxyPass_;
        proxy = std::move(options);
        proxySource = "form";
    } else if (app.bots != nullptr) {
        const bot::ProxyPool& pool = app.bots->proxyPool();
        const auto entries = pool.entries();
        const auto available = std::find_if(entries.begin(), entries.end(),
                                            [](const bot::ProxyEntry& entry) { return !entry.isDown(); });
        if (available == entries.end() && !entries.empty()) {
            signInStatus_ = "No usable proxy in the pool";
            return;
        }
        if (available != entries.end()) {
            net::Socks5Options options;
            options.host = available->host;
            options.port = available->port;
            options.username = available->user;
            if (!available->credentialKey.empty()) {
                const core::Result<std::string> password =
                    app.secrets.load(available->credentialKey);
                if (!password.hasError()) {
                    options.password = password.value();
                }
            }
            proxy = std::move(options);
            proxySource = "pool";
        }
    }

    uint64_t request;
    {
        const std::lock_guard lock(googleUrlMutex_);
        request = ++googleUrlRequest_;
        googleUrlPending_ = true;
        pendingGoogleUrl_.clear();
        signInStatus_ = proxy.has_value()
                            ? ("asking the server where sign-in starts (via " + proxy->host +
                               ":" + std::to_string(proxy->port) + ", " + proxySource + ")...")
                            : "asking the server where sign-in starts (direct)...";
    }
    LUM_INFO("ui.bots", "[google] sign-in URL fetch starting, proxy=%s (%s)",
             proxy.has_value()
                 ? (proxy->host + ":" + std::to_string(proxy->port)).c_str()
                 : "direct",
             proxySource);
    const auto fetchLinks = [this, proxy, request, client = std::move(client),
                             rid = std::move(config.clientRid), mac = std::move(config.clientMac),
                             wk = std::move(config.clientWk)] {
        bot::GrowtopiaAuthenticator auth(client);
        auth.setIdentity(rid, mac, wk);
        if (proxy.has_value()) {
            auth.setProxy(*proxy);
        }
        const core::Result<game::DashboardLinks> links = auth.fetchDashboardLinks();
        const std::lock_guard lock(googleUrlMutex_);
        if (request != googleUrlRequest_) return;
        googleUrlPending_ = false;
        if (links.hasError()) {
            LUM_WARN("ui.bots", "[google] dashboard fetch failed: %s",
                     links.error().toString().c_str());
            signInStatus_ = "could not reach the dashboard: " + links.error().toString();
            return;
        }
        const std::string& entry = links.value().google;
        if (entry.empty()) {
            LUM_WARN("ui.bots", "[google] dashboard answered but offered no Google entry");
            signInStatus_ = "the server did not offer a Google sign-in";
            return;
        }
        LUM_INFO("ui.bots", "[google] entry URL obtained (%zu chars), opening the pane", entry.size());
        pendingGoogleUrl_ = entry;
    };
    const core::Status scheduled = app.tasks.submit(fetchLinks);
    if (!scheduled.isOk()) {
        const std::lock_guard lock(googleUrlMutex_);
        googleUrlPending_ = false;
        signInStatus_ = "could not schedule the task: " + scheduled.error().toString();
    }
}

} // namespace zephyr::ui
