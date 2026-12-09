#include "UI/Panels/PlayerPanel.hpp"
#include "UI/UIChrome.hpp"
#include "UI/UITheme.hpp"
#include "UI/UIWidgets.hpp"
#include "UI/PanelSettings.hpp"

#include <algorithm>
#include <cctype>
#include <map>
#include <string_view>
#include <tuple>
#include <utility>
#include <vector>

#include <imgui.h>

#include "Bot/BotManager.hpp"
#include "Core/Application.hpp"
#include "Game/Text/ColorCodes.hpp"
#include "UI/Components/DataTable.hpp"

namespace zephyr::ui {

void PlayerPanel::draw(PanelContext& context) {
    core::AppContext& app = *context.app;
    beginPanelPage("players");

    if (!settingsSeeded_) {
        // The filter is a view preference, but it is still a preference: it is
        // read from the file once, so the page opens the way it was left.
        onlyLocal_ = configBool(app, "ui.players_local_only", onlyLocal_);
        settingsSeeded_ = true;
    }

    if (app.bots == nullptr || app.bots->count() == 0) {
        emptyState("No bots", "Add a bot on the Bots page to see its players here.");
        endPanelPage();
        return;
    }

    searchInput("players_filter", filter_, "Search players");
    const float localWidth = toggleSwitchWidth("Local only");
    ImGui::SameLine();
    const float filterSpace = ImGui::GetContentRegionAvail().x;
    if (filterSpace < localWidth) {
        ImGui::NewLine();
    } else {
        ImGui::SetCursorPosX(ImGui::GetCursorPosX() + filterSpace - localWidth);
    }
    if (toggleSwitch("players_local_only", "Local only", onlyLocal_, localWidth)) {
        persistBool(app, "ui.players_local_only", onlyLocal_);
    }

    struct PlayerRow {
        std::string world;
        game::PlayerManager::RosterEntry player;
    };
    // Filter matches what the user sees: a capitalised name must match a
    // lowercase query, so both sides are folded before comparing.
    const auto folded = [](const std::string& text) {
        std::string out = text;
        std::transform(out.begin(), out.end(), out.begin(),
                       [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
        return out;
    };
    const std::string needle = folded(filter_);
    std::vector<PlayerRow> rows;
    // A net ID is only meaningful inside its world. Prefer the account ID
    // when supplied, and prefer the local bot's view of its own character.
    std::map<std::tuple<std::string, bool, int32_t>, size_t> rowByPlayer;
    bool anyPlayer = false;
    for (const auto* bot : app.bots->all()) {
        if (bot->state() != bot::BotState::InWorld) continue;
        const uint64_t generation = bot->worldGeneration();
        const std::string world = bot->world().name();
        if (world.empty()) continue;
        auto roster = bot->players().rosterSnapshot();
        if (generation != bot->worldGeneration() || bot->state() != bot::BotState::InWorld) continue;
        for (auto& player : roster) {
            anyPlayer = true;
            if (onlyLocal_ && !player.isLocal) continue;
            if (!needle.empty() && folded(game::colorStripped(player.name)).find(needle) == std::string::npos) continue;
            const bool hasAccount = player.userId > 0;
            const auto key = std::tuple{world, hasAccount, hasAccount ? player.userId : player.netId};
            const auto [entry, inserted] = rowByPlayer.try_emplace(key, rows.size());
            if (inserted) {
                rows.push_back({world, std::move(player)});
            } else if (player.isLocal && !rows[entry->second].player.isLocal) {
                rows[entry->second].player = std::move(player);
            }
        }
    }

    if (rows.empty()) {
        if (!needle.empty()) {
            emptyState("No players match the filter");
        } else if (anyPlayer) {
            emptyState("No local players", "Turn off \"Local only\" to see the other players.");
        } else {
            emptyState("No players in a world");
        }
        endPanelPage();
        return;
    }

    const float tableWidth = ImGui::GetContentRegionAvail().x;
    const float worldWidth = std::clamp(tableWidth * 0.20f, space(18), space(36));
    DataTable table("##players",
                    {{"World", worldWidth, false, true, false, false},
                     {"ID", space(13), false, true, true, false},
                     {"Name", 0.0f, true, true, false, false},
                     {"X", space(10), false, true, true, false},
                     {"Y", space(10), false, true, true, false},
                     {"State", space(23), false, true, false, false},
                     {"Local", space(16), false, false, false, false}},
                    ImGuiTableFlags_BordersInnerH | ImGuiTableFlags_RowBg | ImGuiTableFlags_ScrollY,
                    DataTable::ColumnLayout::Fixed);
    // The table owns which column is sorted; the panel owns the comparator.
    // Reading the state before begin() applies last frame's header click.
    {
        const int sortColumn = std::max(0, table.sortedColumn());
        const bool ascending = table.ascending();
        const auto by = [sortColumn](const PlayerRow& a, const PlayerRow& b) {
            switch (sortColumn) {
                case 0: return a.world < b.world;
                case 1: return a.player.netId < b.player.netId;
                case 3: return a.player.x < b.player.x;
                case 4: return a.player.y < b.player.y;
                case 5: return std::string_view(game::toString(a.player.state)) <
                               game::toString(b.player.state);
                default: return game::colorStripped(a.player.name) < game::colorStripped(b.player.name);
            }
        };
        std::sort(rows.begin(), rows.end(), [by, ascending](const PlayerRow& a, const PlayerRow& b) {
            if (by(a, b)) return ascending;
            if (by(b, a)) return !ascending;
            return std::tie(a.world, a.player.netId) < std::tie(b.world, b.player.netId);
        });
    }
    if (table.begin(ImVec2(0.0f, ImGui::GetContentRegionAvail().y))) {
        for (const PlayerRow& row : rows) {
            if (!table.nextRow()) continue;
            table.textCell(0, row.world);
            table.numberCell(1, std::to_string(row.player.netId));
            const float width = table.nextColumn(2);
            growtopiaText(row.player.name, ImGui::GetColorU32(ImGuiCol_Text), width);
            table.numberCell(3, std::to_string(row.player.x));
            table.numberCell(4, std::to_string(row.player.y));
            table.textCell(5, game::toString(row.player.state),
                           row.player.state == game::PlayerState::Idle ? StatusKind::Idle : StatusKind::Neutral);
            if (row.player.isLocal) table.textCell(6, "Local", StatusKind::Success);
        }
    }
    table.end();

    endPanelPage();
}

} // namespace zephyr::ui
