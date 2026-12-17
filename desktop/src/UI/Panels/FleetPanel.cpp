#include "UI/Panels/FleetPanel.hpp"

#include "UI/UIIcons.hpp"
#include "UI/PanelSettings.hpp"

#include <algorithm>
#include <string>
#include <string_view>
#include <tuple>
#include <vector>

#include <imgui.h>

#include "Bot/BotManager.hpp"
#include "Bot/BotProxyStatus.hpp"
#include "Core/Application.hpp"
#include "UI/Components/DataTable.hpp"
#include "UI/Panels/BotStatusText.hpp"
#include "UI/UIAsync.hpp"
#include "UI/UIFonts.hpp"
#include "UI/UIChrome.hpp"
#include "UI/UITheme.hpp"
#include "UI/UIWidgets.hpp"

namespace zephyr::ui {

namespace {

enum Column {
    kColId = 0,
    kColName,
    kColLevel,
    kColPing,
    kColStatus,
    kColProxy,
    kColWorld,
    kColPosition,
    kColGems,
    kColMalady,
};

std::string compactGems(uint64_t gems) {
    if (gems >= 1000000) return formatCount(gems);
    if (gems >= 1000) return std::to_string(gems / 1000) + "K";
    return std::to_string(gems);
}

/// A bot is "online" for the counters when its session is up, which is the same
/// rule the header uses: connected, in a world, or on its way into one.
bool countedOnline(const bot::BotSnapshot& snapshot) {
    switch (snapshot.state) {
    case bot::BotState::Connected:
    case bot::BotState::JoiningServer:
    case bot::BotState::EnteringWorld:
    case bot::BotState::InWorld:
        return true;
    default:
        return false;
    }
}

std::string_view liveProxyOf(const bot::BotSnapshot& snapshot) {
    return snapshot.activeProxy.empty() ? snapshot.proxy : snapshot.activeProxy;
}

bool failedBot(const bot::BotSnapshot& snapshot) {
    return snapshot.state == bot::BotState::Error || snapshot.state == bot::BotState::Banned;
}

void sortFleet(std::vector<bot::BotSnapshot>& rows, int column, bool ascending, bool hideJammerNames) {
    if (column < 0) return;
    const auto byColumn = [column, hideJammerNames](const bot::BotSnapshot& a,
                                                   const bot::BotSnapshot& b) {
        switch (column) {
        case kColId: return a.id < b.id;
        case kColName: return botDisplayName(a, hideJammerNames) < botDisplayName(b, hideJammerNames);
        case kColLevel: return std::tie(a.hasLevel, a.level) < std::tie(b.hasLevel, b.level);
        case kColPing: return a.pingMs < b.pingMs;
        case kColStatus: return std::tie(a.loginHoldKind, a.state) < std::tie(b.loginHoldKind, b.state);
        case kColProxy: return liveProxyOf(a) < liveProxyOf(b);
        case kColWorld: return botWorldLabel(a) < botWorldLabel(b);
        case kColPosition: return std::tie(a.x, a.y) < std::tie(b.x, b.y);
        case kColGems: return std::tie(a.hasGemBalance, a.gems) < std::tie(b.hasGemBalance, b.gems);
        case kColMalady: return std::tie(a.hasMalady, a.maladyName) < std::tie(b.hasMalady, b.maladyName);
        default: return false;
        }
    };
    std::stable_sort(rows.begin(), rows.end(), [&](const auto& a, const auto& b) {
        return ascending ? byColumn(a, b) : byColumn(b, a);
    });
}

} // namespace

void FleetPanel::drawRowMenu(PanelContext& context, uint32_t botId) {
    core::AppContext& app = *context.app;

    if (ImGui::MenuItem("Connect")) {
        static_cast<void>(startBotAsync(app, botId));
    }
    // Disconnect is the reference's "Remove" is *not* this; Lucifer's Remove
    // deletes the bot. Zephyr keeps the two apart on purpose, so both are here
    // with names that say which is which.
    if (ImGui::MenuItem("Disconnect")) {
        static_cast<void>(app.bots->stop(botId));
    }
    ImGui::Separator();
    if (ImGui::MenuItem("Open console")) {
        context.openConsoleForBot = botId;
    }
    ImGui::Separator();
    if (armedRemove_ == botId) {
        if (ImGui::MenuItem("Confirm remove")) {
            static_cast<void>(app.bots->remove(botId));
            if (context.selectedBotId == botId) {
                context.selectedBotId = 0;
            }
            armedRemove_ = 0;
        }
    } else if (ImGui::MenuItem("Remove")) {
        // Two presses: removing also drops the credential SecureStorage holds
        // under the bot's key, so one stray click must not do it.
        armedRemove_ = botId;
    }
    if (ImGui::MenuItem("Remove proxy")) {
        // Use the same empty host as the proxy editor to restore direct routing.
        const std::string portText = "0";
        static_cast<void>(app.bots->setProxy(botId, std::string(), portText, std::string(),
                                             std::string()));
    }
}

void FleetPanel::draw(PanelContext& context) {
    core::AppContext& app = *context.app;
    beginPanelPage("fleet");

    if (!settingsSeeded_) {
        // The filter is a view preference, but it is still a preference: it is
        // read from the file once, so the page opens the way it was left.
        onlyOnline_ = configBool(app, "ui.fleet_online_only", onlyOnline_);
        settingsSeeded_ = true;
    }

    if (app.bots == nullptr) {
        emptyState("bot manager unavailable");
        endPanelPage();
        return;
    }

    std::vector<bot::BotSnapshot> rows = app.bots->snapshots();
    std::size_t online = 0;
    std::size_t offline = 0;
    uint64_t totalGems = 0;
    bool hasGemBalance = false;
    for (const bot::BotSnapshot& snapshot : rows) {
        if (snapshot.hasGemBalance) {
            totalGems += snapshot.gems;
            hasGemBalance = true;
        }
        if (countedOnline(snapshot)) {
            ++online;
        } else {
            ++offline;
        }
    }
    const std::size_t total = rows.size();

    const ImGuiStyle& style = ImGui::GetStyle();
    searchInput("fleet_filter", filter_, "Search bots");
    const float onlineWidth = toggleSwitchWidth("Online only");
    ImGui::SameLine();
    const float filterSpace = ImGui::GetContentRegionAvail().x;
    if (filterSpace < onlineWidth) {
        ImGui::NewLine();
    } else {
        ImGui::SetCursorPosX(ImGui::GetCursorPosX() + filterSpace - onlineWidth);
    }
    if (toggleSwitch("fleet_online_only", "Online only", onlyOnline_, onlineWidth)) {
        persistBool(app, "ui.fleet_online_only", onlyOnline_);
    }

    // The maintenance actions at the bottom of the page act on the whole
    // fleet, not on the filtered view, so keep an unfiltered copy.
    const std::vector<bot::BotSnapshot> allRows = rows;

    if (!filter_.empty() || onlyOnline_) {
        std::erase_if(rows, [&](const bot::BotSnapshot& snapshot) {
            if (onlyOnline_ && !countedOnline(snapshot)) {
                return true;
            }
            if (filter_.empty()) {
                return false;
            }
            const std::string haystack = botDisplayName(snapshot, context.hideJammerBotNames) + ' ' +
                                         (snapshot.hiddenBySignalJammer ? std::string() : snapshot.username) + ' ' +
                                         botWorldLabel(snapshot) + ' ' + snapshot.proxy;
            return haystack.find(filter_) == std::string::npos;
        });
    }

    const std::string removeTitle = "Remove " + std::to_string(pendingRemoval_.size()) +
                                    (pendingRemoval_.size() == 1 ? " bot?" : " bots?");
    if (confirmAction("fleet_remove_failed", confirmRemoval_, removeTitle,
                      "The affected bots and their saved credentials will be deleted.",
                      "Remove bots")) {
        bool removed = false;
        for (const bot::BotSnapshot& snapshot : allRows) {
            if (failedBot(snapshot) && std::ranges::find(pendingRemoval_, snapshot.id) != pendingRemoval_.end() &&
                app.bots->remove(snapshot.id).isOk()) {
                removed = true;
                if (context.selectedBotId == snapshot.id) context.selectedBotId = 0;
            }
        }
        if (removed) static_cast<void>(app.bots->save());
        pendingRemoval_.clear();
    }

    if (rows.empty()) {
        if (total == 0) {
            emptyState("No bots yet", "Add a bot on the Bots page to see it here.");
        } else {
            emptyState("No bots match the filter");
        }
        endPanelPage();
        return;
    }

    const float footerWidth = ImGui::GetContentRegionAvail().x;
    const float maintenanceWidth =
        ImGui::CalcTextSize(icon::Wrench).x + ImGui::CalcTextSize("Maintenance").x + space(6);
    const float statGap = style.ItemSpacing.x;
    const float minStatWidth = space(23);
    const bool inlineMaintenance =
        footerWidth >= 4.0f * minStatWidth + 4.0f * statGap + maintenanceWidth;
    const float statsWidth =
        inlineMaintenance ? footerWidth - maintenanceWidth - statGap : footerWidth;
    const int statColumns = statsWidth >= 4.0f * minStatWidth + 3.0f * statGap ? 4 : 2;
    const float statWidth =
        (statsWidth - static_cast<float>(statColumns - 1) * statGap) / static_cast<float>(statColumns);
    const float footerRowHeight = ImGui::GetFrameHeight();
    const int footerRows = 4 / statColumns + static_cast<int>(!inlineMaintenance);
    const float footerHeight = static_cast<float>(footerRows) *
                                   (footerRowHeight + style.ItemSpacing.y) +
                               style.ItemSpacing.y * 2.0f + style.SeparatorSize;
    const float tableHeight =
        std::max(ImGui::GetContentRegionAvail().y - footerHeight,
                 ImGui::GetTextLineHeightWithSpacing() * 6.0f);

    // Fixed column topology, adaptive widths. Name is the stretch column now:
    // at 1100x700 it absorbs the leftover width instead of a trailing empty
    // spacer, which is what truncated bot names at 140px. Gems stays a real
    // fixed, right-aligned column; as the stretch column it was squeezed off
    // the right edge at 1120 and every width below that. DataTable keeps the
    // columns resizable and reorderable, with no horizontal scroll (G-4).
    const float fleetWidth = ImGui::GetContentRegionAvail().x;
    const float idW = ImGui::CalcTextSize("8888").x;
    float nameW = 180.0f;
    float levelW = 64.0f;
    float pingW = 62.0f;
    float statusW = 110.0f;
    float proxyW = 100.0f;
    float worldW = 84.0f;
    float positionW = 80.0f;
    float gemsW = 56.0f;
    float maladyW = 170.0f;
    if (fleetWidth < 1020.0f) {
        nameW = 110.0f;
        levelW = 56.0f;
        pingW = 58.0f;
        statusW = 80.0f;
        proxyW = 80.0f;
        worldW = 70.0f;
        positionW = 70.0f;
        gemsW = 56.0f;
        maladyW = 123.0f;
    }
    if (fleetWidth < 850.0f) {
        nameW = 90.0f;
        levelW = 48.0f;
        pingW = 54.0f;
        statusW = 70.0f;
        proxyW = 64.0f;
        worldW = 56.0f;
        positionW = 58.0f;
        gemsW = 48.0f;
        maladyW = 94.0f;
    }

    DataTable table("##fleetlist",
                    {{"ID", idW, false, true, true, false},
                     {"Name", nameW, true, true, false, false},
                     {"Level", levelW, false, true, true, false},
                     {"Ping", pingW, false, true, true, false},
                     {"Status", statusW, false, true, false, false},
                     {"Proxy", proxyW, false, true, false, false},
                     {"World", worldW, false, true, false, false},
                     {"Position", positionW, false, true, false, false},
                     {"Gems", gemsW, false, true, true, false},
                     {"Malady", maladyW, false, true, false, false}},
                    ImGuiTableFlags_BordersInnerH | ImGuiTableFlags_RowBg | ImGuiTableFlags_ScrollY,
                    DataTable::ColumnLayout::Fixed, true);
    sortFleet(rows, table.sortedColumn(), table.ascending(), context.hideJammerBotNames);

    const float tableWidth = ImGui::GetContentRegionAvail().x;
    const bool tableVisible = table.begin(ImVec2(0.0f, tableHeight));
    if (tableVisible) {
        for (const bot::BotSnapshot& snapshot : rows) {
            ImGui::PushID(static_cast<int>(snapshot.id));
            if (table.nextRow()) {
                // The row's screen rectangle, taken from the table body's own
                // origin. GetCursorScreenPos() inside a table body returns the
                // right edge of the cell layout rather than the row start, which
                // is what made the hover test below compare against x=1074.
                const ImVec2 tableOrigin = ImGui::GetCursorScreenPos();
                const ImVec2 rowMin(tableOrigin.x, tableOrigin.y);
                const float rowHeight = ImGui::GetTextLineHeightWithSpacing();
                table.textCell(kColId, std::to_string(snapshot.id), StatusKind::Idle);

                // The name cell is the row's selector and its right-click target.
                const float nameWidth = table.nextColumn(kColName);
                const ImVec2 nameOrigin = ImGui::GetCursorScreenPos();
                const bool selected = context.selectedBotId == snapshot.id;
                const auto& fullName = botDisplayName(snapshot, context.hideJammerBotNames);
                std::string_view name = fullName;
                const auto at = name.find('@');
                if (at != std::string_view::npos && at > 0 &&
                    name.find('.', at + 1) != std::string_view::npos) {
                    name = name.substr(0, at);
                }
                const std::string shownName = ellipsize(name, nameWidth);
                const std::string selector = shownName + "###fleet_name";
                ImGui::PushStyleVar(ImGuiStyleVar_SelectableTextAlign, ImVec2(0.5f, 0.0f));
                if (ImGui::Selectable(selector.c_str(), selected,
                                      ImGuiSelectableFlags_SpanAllColumns |
                                          ImGuiSelectableFlags_AllowOverlap,
                                      ImVec2(0.0f, ImGui::GetTextLineHeight()))) {
                    context.selectedBotId = snapshot.id;
                }
                ImGui::PopStyleVar();
                // Right-click opens the row menu. ImGui needs the item to have
                // been hovered *and* the button pressed in this frame, and the
                // popup keyed by id so two rows never share one.
                // The menu opens on a right-click anywhere in the row.
                // OpenPopup is scoped by the current ID stack, so it runs inside
                // the same PushID(button id) block BeginPopup later runs in.
                {
                    // The whole row, tested against the mouse position rather
                    // than an item's hover state: the row is several items (the
                    // selectable, the status dot, the proxy text), and only the
                    // Name selectable would ever report hover on its own.
                    //
                    // `IsMouseClicked` rather than `IsMouseReleased`: OpenPopup
                    // must run in the same frame the popup's owner is hovered,
                    // and a release arrives one frame after the press, by which
                    // time the row may no longer be the hovered one.
                    const ImVec2 rowMax(rowMin.x + tableWidth, rowMin.y + rowHeight);
                    const bool inRow = ImGui::IsMouseHoveringRect(rowMin, rowMax);
                    if (inRow && ImGui::IsMouseClicked(ImGuiMouseButton_Right)) {
                        menuBotId_ = snapshot.id;
                        armedRemove_ = 0;
                        ImGui::OpenPopup("##fleet_row_menu");
                    }
                }
                if (shownName != fullName && ImGui::IsItemHovered() &&
                    ImGui::IsMouseHoveringRect(nameOrigin,
                        ImVec2(nameOrigin.x + nameWidth, nameOrigin.y + rowHeight)) &&
                    !ImGui::IsMouseDown(ImGuiMouseButton_Right)) {
                    setTooltip(fullName);
                }

                if (snapshot.hasLevel) {
                    table.textCell(kColLevel, std::to_string(snapshot.level));
                } else {
                    table.emptyCell(kColLevel);
                }

                if (snapshot.pingMs == 0) {
                    table.emptyCell(kColPing);
                } else {
                    table.textCell(kColPing, std::to_string(snapshot.pingMs) + " ms");
                }

                const std::string hold = loginHoldLabel(snapshot);
                const bool held = !hold.empty();
                const StatusKind statusKind = held ? loginHoldKind(snapshot)
                                                   : botStateKind(snapshot.state);
                table.textCell(kColStatus, held ? hold.c_str() : bot::toString(snapshot.state),
                               statusKind);
                if (held && ImGui::IsItemHovered()) {
                    setTooltip(snapshot.loginHoldReason.empty() ? hold : snapshot.loginHoldReason);
                }

                // Proxy: the live path, not the configuration. A bot whose
                // config names a proxy it is not using must not read as proxied
                // (BotProxyStatus exists for exactly this).
                const std::string_view liveProxy = liveProxyOf(snapshot);
                if (liveProxy.empty()) {
                    table.emptyCell(kColProxy, "direct");
                } else {
                    table.textCell(kColProxy, liveProxy);
                }

                table.textCell(kColWorld, botWorldLabel(snapshot));

                if (!botHasWorld(snapshot)) {
                    table.emptyCell(kColPosition);
                } else {
                    table.textCell(kColPosition, std::to_string(snapshot.x) + ":" +
                                                     std::to_string(snapshot.y));
                }

                if (snapshot.hasGemBalance) {
                    const std::string exact = std::to_string(snapshot.gems);
                    const std::string compact = compactGems(snapshot.gems);
                    table.textCell(kColGems, compact);
                    if (compact != exact && ImGui::IsItemHovered()) setTooltip(exact);
                } else {
                    table.emptyCell(kColGems);
                }

                if (!snapshot.hasMalady) {
                    table.emptyCell(kColMalady);
                } else {
                    std::string label = snapshot.maladyName.empty() ? "Active" : snapshot.maladyName;
                    if (snapshot.maladyRemainingMs) {
                        const uint64_t minutes = (*snapshot.maladyRemainingMs + 59999) / 60000;
                        label += " (" + std::to_string(minutes / 60) + "h " +
                                 std::to_string(minutes % 60) + "m)";
                    }
                    table.textCell(kColMalady, label, StatusKind::Warning);
                }

                if (menuBotId_ == snapshot.id && ImGui::BeginPopup("##fleet_row_menu", ImGuiWindowFlags_NoMove)) {
                    drawRowMenu(context, snapshot.id);
                    ImGui::EndPopup();
                }
            }
            ImGui::PopID();
        }
    }
    table.end();

    ImGui::Separator();
    const Palette p = palette();
    int statIndex = 0;
    const auto metric = [&](const char* label, const std::string& value,
                            StatusKind kind, const char* hint) {
        if (statIndex++ % statColumns != 0) ImGui::SameLine(0.0f, statGap);
        const ImVec2 origin = ImGui::GetCursorScreenPos();
        ImGui::Dummy(ImVec2(statWidth, footerRowHeight));

        ImDrawList* draw = ImGui::GetWindowDrawList();
        const float textY = origin.y + (footerRowHeight - ImGui::GetTextLineHeight()) * 0.5f;
        const float labelWidth = ImGui::CalcTextSize(label).x;
        const float innerGap = space(2);
        const float valueSpace = std::max(0.0f, statWidth - labelWidth - innerGap);
        const std::string shown = ellipsize(value, valueSpace);
        draw->AddText(ImVec2(origin.x, textY), ImGui::GetColorU32(p.textMuted), label);
        if (valueSpace > 0.0f) {
            draw->AddText(ImVec2(origin.x + labelWidth + innerGap, textY),
                          ImGui::GetColorU32(statusColor(kind)), shown.c_str());
        }
        if (ImGui::IsItemHovered()) {
            if (hint != nullptr) setTooltip(hint);
            else if (shown != value) setTooltip(value);
        }
    };
    metric("Online", std::to_string(online), StatusKind::Success, "Connected or entering a world");
    metric("Offline", std::to_string(offline), StatusKind::Idle, "Not connected");
    metric("Total", std::to_string(total), StatusKind::Neutral, "All bots");
    const std::string gemTotal = hasGemBalance ? std::to_string(totalGems) : std::string();
    metric("Gems", hasGemBalance ? compactGems(totalGems) : "-", StatusKind::Neutral,
           hasGemBalance ? gemTotal.c_str() : nullptr);

    if (inlineMaintenance) ImGui::SameLine(0.0f, statGap);
    const float footerSpace = ImGui::GetContentRegionAvail().x;
    ImGui::SetCursorPosX(ImGui::GetCursorPosX() + std::max(0.0f, footerSpace - maintenanceWidth));
    if (actionButton(icon::Wrench, "Maintenance", true, nullptr, 0, maintenanceWidth,
                     ButtonVariant::Quiet)) {
        ImGui::OpenPopup("##fleet_maintenance");
    }
    if (ImGui::BeginPopup("##fleet_maintenance", ImGuiWindowFlags_NoMove)) {
        if (ImGui::MenuItem("Remove failed bots", nullptr, false,
                            std::ranges::any_of(allRows, failedBot))) {
            pendingRemoval_.clear();
            for (const bot::BotSnapshot& snapshot : allRows) {
                if (failedBot(snapshot)) pendingRemoval_.push_back(snapshot.id);
            }
            confirmRemoval_ = true;
        }
        ImGui::SetItemTooltip("Remove bots whose last session ended in an error or a ban");
        if (ImGui::MenuItem("Remove location-banned proxies")) {
            // A "location banned" bot is one whose login hold says the account or
            // its address was refused. The proxy is cleared rather than the bot
            // deleted, because the account is usually still good and the address is
            // what was burned.
            std::vector<uint32_t> cleared;
            for (const bot::BotSnapshot& snapshot : allRows) {
                if (snapshot.loginHoldKind == "banned") {
                    cleared.push_back(snapshot.id);
                }
            }
            for (const uint32_t id : cleared) {
                static_cast<void>(app.bots->setProxy(id, std::string(), std::string("0"),
                                                     std::string(), std::string()));
            }
        }
        ImGui::SetItemTooltip("Clear the proxy for bots with a location ban");
        if (ImGui::MenuItem("Remove offline proxies")) {
            // Offline bots keep their proxy address so the next start leaves from
            // the same place, which is deliberate (sticky addressing). Clearing it
            // for a bot that is *not* running is therefore safe and is what this
            // button is for: a pool that has gone bad is not worth a reconnect each.
            std::vector<uint32_t> cleared;
            for (const bot::BotSnapshot& snapshot : allRows) {
                if (!countedOnline(snapshot) && !snapshot.proxy.empty()) {
                    cleared.push_back(snapshot.id);
                }
            }
            for (const uint32_t id : cleared) {
                static_cast<void>(app.bots->setProxy(id, std::string(), std::string("0"),
                                                     std::string(), std::string()));
            }
        }
        ImGui::SetItemTooltip("Clear the proxy for bots that are offline");
        ImGui::EndPopup();
    }

    endPanelPage();
}

} // namespace zephyr::ui
