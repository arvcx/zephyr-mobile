#include "UI/Panels/SwitchPanel.hpp"
#include "UI/Components/DataTable.hpp"
#include "UI/Panels/AccountFile.hpp"
#include "UI/Panels/BotStatusText.hpp"
#include "UI/UIAsync.hpp"
#include "UI/UIChrome.hpp"
#include "UI/UINotify.hpp"
#include "UI/UIWidgets.hpp"

#include <algorithm>
#include <array>
#include <string>
#include <vector>

#include <imgui.h>

#include "Bot/BotManager.hpp"
#include "Bot/BotProxyStatus.hpp"
#include "Core/Application.hpp"
#include "UI/Panels/BotStatusText.hpp"
#include "UI/UIIcons.hpp"
namespace zephyr::ui {

namespace {

/// Column indices, shared by the sort and the row drawing. Kept as constants
/// because a sort that disagrees with the cell order sorts the wrong field,
/// which is invisible until someone notices World sorted by name.
enum SwitchColumn {
    kColActive = 0,
    kColBot,
    kColState,
    kColWorld,
    kColLevel,
    kColMalady,
    kColPing,
    kColUptime,
    kColScript,
    kColProxy,
    kColActions,
};

bool online(zephyr::bot::BotState state) {
    using zephyr::bot::BotState;
    return state == BotState::Connected || state == BotState::InWorld;
}

/// One row of the resolved table, so the sort and the drawing agree on what a
/// row is and the proxy status is computed once, before drawing, on the frame
/// thread reading a snapshot rather than a live Bot.
struct Row {
    zephyr::bot::BotSnapshot snapshot;
    zephyr::bot::BotProxyStatus proxy;
};

void sortRows(std::vector<Row>& rows, int column, bool ascending, bool hideJammerNames) {
    if (column < 0 || column == kColActions || column == kColActive) {
        return;
    }
    const auto byText = [ascending](const std::string& a, const std::string& b) {
        const int compared = _stricmp(a.c_str(), b.c_str());
        return ascending ? compared < 0 : compared > 0;
    };
    std::stable_sort(rows.begin(), rows.end(), [&](const Row& a, const Row& b) {
        switch (column) {
        case kColBot:
            return byText(botDisplayName(a.snapshot, hideJammerNames),
                          botDisplayName(b.snapshot, hideJammerNames));
        case kColState:
            return ascending ? static_cast<int>(a.snapshot.state) < static_cast<int>(b.snapshot.state)
                             : static_cast<int>(a.snapshot.state) > static_cast<int>(b.snapshot.state);
        case kColWorld:
            return byText(botWorldLabel(a.snapshot), botWorldLabel(b.snapshot));
        case kColLevel:
            return ascending ? a.snapshot.level < b.snapshot.level
                             : a.snapshot.level > b.snapshot.level;
        case kColMalady:
            return ascending ? static_cast<int>(a.snapshot.hasMalady) < static_cast<int>(b.snapshot.hasMalady)
                             : static_cast<int>(a.snapshot.hasMalady) > static_cast<int>(b.snapshot.hasMalady);
        case kColPing:
            return ascending ? a.snapshot.pingMs < b.snapshot.pingMs
                             : a.snapshot.pingMs > b.snapshot.pingMs;
        case kColUptime:
            return ascending ? a.snapshot.uptimeMs < b.snapshot.uptimeMs
                             : a.snapshot.uptimeMs > b.snapshot.uptimeMs;
        case kColScript:
            return byText(a.snapshot.scriptName, b.snapshot.scriptName);
        case kColProxy:
            return ascending ? static_cast<int>(a.proxy.state) < static_cast<int>(b.proxy.state)
                             : static_cast<int>(a.proxy.state) > static_cast<int>(b.proxy.state);
        default:
            return false;
        }
    });
}

} // namespace

void SwitchPanel::draw(PanelContext& context) {
    beginPanelPage("switch", ImGui::GetContentRegionAvail(),
                   ImGuiWindowFlags_NoScrollbar | ImGuiWindowFlags_NoScrollWithMouse);

    core::AppContext& app = *context.app;
    if (app.bots == nullptr) {
        emptyState("bot manager unavailable");
        endPanelPage();
        return;
    }

    // A dropped .txt is imported before the snapshot is taken, so the rows for
    // the accounts it created are already there in this frame.
    importDroppedFiles(context);

    const std::vector<zephyr::bot::BotSnapshot> snapshots = app.bots->snapshots();
    const zephyr::bot::ProxyPool& pool = app.bots->proxyPool();

    // Resolve every row's proxy status once, up front, from the snapshot and the
    // pool. Doing it here rather than inside the draw loop means the toolbar
    // summary, the filter and the cells all count the same way, and it is the
    // single seam the SOCKS5 health-check rework plugs into.
    std::vector<Row> rows;
    rows.reserve(snapshots.size());
    for (const zephyr::bot::BotSnapshot& snapshot : snapshots) {
        rows.push_back(Row{snapshot, zephyr::bot::resolveProxyStatus(snapshot, pool)});
    }

    const zephyr::bot::ManagerStats stats = app.bots->stats();
    size_t proxied = 0;
    size_t direct = 0;
    for (const Row& row : rows) {
        using zephyr::bot::ProxyLinkState;
        if (row.proxy.state == ProxyLinkState::Proxied) {
            ++proxied;
        } else if (row.proxy.state == ProxyLinkState::Direct) {
            ++direct;
        }
    }

    if (beginToolbarRow("switch_toolbar")) {
        ImGui::AlignTextToFramePadding();
        const ImGuiStyle& style = ImGui::GetStyle();
        // Button width from the label's own text size, so an icon+word that is
        // wider than a guess is never clipped. The old fixed widths were the
        // reason "Disconnect all" read as "Disconnect a".
        const auto buttonWidth = [&](const char* text) {
            return ImGui::CalcTextSize(text).x + style.FramePadding.x * 2.0f + 10.0f;
        };
        const char* connectLabel = icon::label(icon::RunCircle, "Connect all");
        const char* disconnectLabel = icon::label(icon::StopCircle, "Disconnect all");

        if (ImGui::Button(connectLabel, ImVec2(buttonWidth(connectLabel), 0.0f))) {
            // The fleet start can be refused before it spends a login (no proxy
            // for more than one bot), and a refusal that only reached the log
            // would read as a dead button here.
            const core::Status status = startAllBotsAsync(app);
            status_ = status.isOk() ? "Connecting every bot" : status.error().toString();
        }
        ImGui::SameLine();
        if (ImGui::Button(disconnectLabel, ImVec2(buttonWidth(disconnectLabel), 0.0f))) {
            static_cast<void>(app.bots->stopAll());
        }
        // No manual Save: imports save on import (below), and every Bot
        // Manager mutation in the panels saves right after it runs.
        ImGui::SameLine();
        // Imported here rather than on a separate screen because this page is
        // the fleet a user switches between: a dropped list should land where
        // the new rows can be seen. Icon-only so the summary keeps its room at
        // 860px; the tooltip states the two line formats.
        if (ImGui::Button(icon::New)) {
            importFileDialog(context);
        }
        setTooltip("Import accounts from a .txt: name|ltoken, "
                   "name|MAC:RID:WK:TOKEN, or user|password (legacy or Google). "
                   "Drop a .txt on this page to do the same.");
        ImGui::SameLine();
        // Proxy filter. Narrows the rows in memory; no query of its own.
        const char* filters[] = {"All", "Proxied", "Direct"};
        ImGui::SetNextItemWidth(110.0f);
        ImGui::Combo("##proxyfilter", &proxyFilter_, filters, 3);
        ImGui::SameLine();
        ImGui::TextUnformatted(icon::Bots);
        ImGui::SameLine();
        // Just the split this page filters by. The online and in-world counts
        // were here too, which is what the status bar already prints: at 720px
        // the line was cut mid-word rather than stating anything.
        textEllipsizedCurrent(countLabel(stats.total, "bot") + " · " +
                                  countLabel(proxied, "proxied", "proxied") + " · " +
                                  countLabel(direct, "direct", "direct"),
                              StatusKind::Idle);
    }
    endToolbarRow();

    if (rows.empty()) {
        emptyState("No bots yet", "Add a bot on the Bots page to move it between worlds.");
        endPanelPage();
        return;
    }

    // Apply the filter after resolving, so the summary above counts every bot
    // while the table shows the picked subset.
    std::vector<Row> visible;
    visible.reserve(rows.size());
    for (const Row& row : rows) {
        using zephyr::bot::ProxyLinkState;
        if (proxyFilter_ == 1 && row.proxy.state != ProxyLinkState::Proxied) {
            continue;
        }
        if (proxyFilter_ == 2 && row.proxy.state != ProxyLinkState::Direct) {
            continue;
        }
        visible.push_back(row);
    }

    if (visible.empty()) {
        emptyState("No bots match the filter");
        if (!status_.empty()) {
            ImGui::Separator();
            coloredText(status_, StatusKind::Idle);
        }
        endPanelPage();
        return;
    }

    // The shared table: fixed columns plus one stretch, resizable and
    // reorderable, no horizontal scroll, ellipsis with a tooltip, sortable headers.
    // World stretches because world names are the variable-length field.
    //
    // The optional columns are dropped by width. A fixed nine-column set came to
    // ~870px, so on the documented 720px window the actions column landed past
    // the table's right edge -- where ImGui hover-tests nothing -- and Connect
    // was drawn but unpressable. The reverse map translates a table column back
    // to its logical column so the sort still sorts the field the header named.
    const float tableWidth = ImGui::GetContentRegionAvail().x;
    std::vector<TableColumn> columns;
    std::array<int, kColActions + 1> columnIndex;
    std::array<int, kColActions + 1> logicalOf;
    columnIndex.fill(-1);
    logicalOf.fill(-1);
    const auto addColumn = [&](int logical, TableColumn column) {
        columnIndex[static_cast<size_t>(logical)] = static_cast<int>(columns.size());
        logicalOf[static_cast<size_t>(columns.size())] = logical;
        columns.push_back(std::move(column));
    };
    // The world column is the stretch one, so every pixel the fixed columns give
    // back goes to the header that was reading "W.". The values still ellipsise
    // with a tooltip at narrow widths.
    //
    // Widths are sized against the 1100x700 target (table ~880px): every header
    // label must fit in full -- DataTable ellipsises a too-narrow header and
    // keeps the full label on hover, but a header that only reads on hover is
    // the truncated-heading defect this page is fixing. Bot and State are the
    // widest fixed columns on purpose: bot names were truncating at 124px and
    // "Authenticating" at 104px. Script (the lowest-value column) only joins
    // at >= 1000px so the stretch World column keeps ~70px at the target
    // width instead of ~10px.
    addColumn(kColActive, {"Active", 56.0f, false, false, false, false});
    addColumn(kColBot, {"Bot", 148.0f, false, true, false, false});
    addColumn(kColState, {"State", 128.0f, false, true, false, false});
    addColumn(kColWorld, {"World", 0.0f, true, true, false, false});
    addColumn(kColLevel, {"Level", 60.0f, false, true, true, false});
    addColumn(kColMalady, {"Malady", 70.0f, false, true, false, false});
    addColumn(kColPing, {"Ping", 60.0f, false, true, true, false});
    if (tableWidth >= 800.0f) {
        addColumn(kColUptime, {"Uptime", 78.0f, false, true, true, false});
    }
    if (tableWidth >= 1000.0f) {
        addColumn(kColScript, {"Script", 88.0f, false, true, false, false});
    }
    if (tableWidth >= 610.0f) {
        addColumn(kColProxy, {"Proxy", 100.0f, false, true, false, false});
    }
    addColumn(kColActions, {"", 108.0f, false, false, false, true});

    // The column set changes with the width, and ImGui reconciles the columns
    // by position when a table's set changes between frames: resizing the
    // window across a breakpoint reordered the tail (the action icons landed in
    // the Proxy column and "Script" moved after them). A table id per set means
    // the new layout starts as a new table instead of being reconciled against
    // the old one. Crossing a breakpoint costs one frame, which is correct.
    std::string tableId = "##switchtable";
    if (tableWidth < 610.0f) {
        tableId += "_min";
    } else if (tableWidth < 800.0f) {
        tableId += "_no_script";
    } else if (tableWidth < 1000.0f) {
        tableId += "_no_script_uptime";
    }
    DataTable table(tableId.c_str(), std::move(columns),
                    ImGuiTableFlags_Borders | ImGuiTableFlags_RowBg | ImGuiTableFlags_ScrollY);

    const int sorted = table.sortedColumn();
    sortRows(visible,
             sorted >= 0 && sorted < static_cast<int>(logicalOf.size()) ? logicalOf[sorted] : -1,
             table.ascending(), context.hideJammerBotNames);

    // Reserve a line for the status message when there is one, so the table
    // never pushes it below the fold. The page itself does not scroll.
    const float statusHeight =
        status_.empty() ? 0.0f : (ImGui::GetTextLineHeightWithSpacing() + 8.0f);
    const bool tableVisible =
        table.begin(ImVec2(0.0f, std::max(0.0f, ImGui::GetContentRegionAvail().y - statusHeight)));
    if (tableVisible) {
        for (const Row& row : visible) {
            const zephyr::bot::BotSnapshot& snapshot = row.snapshot;
            ImGui::PushID(static_cast<int>(snapshot.id));
            if (table.nextRow()) {
                // Active: a radio, centred and small.
                static_cast<void>(table.nextColumn(columnIndex[kColActive]));
                // The radio shows the *shared* selection, not a second one of
                // its own: it used to read focusBotId, which nothing else set, so
                // the Bots page and this page could disagree about "active".
                {
                    const float radioSize = ImGui::CalcTextSize("##active").x;
                    const float colWidth = 56.0f;
                    const float offset = std::max(0.0f, (colWidth - radioSize) * 0.5f);
                    ImGui::SetCursorPosX(ImGui::GetCursorPosX() + offset);
                }
                if (ImGui::RadioButton("##active", context.selectedBotId == snapshot.id)) {
                    context.focusBotId = snapshot.id;
                    context.selectedBotId = snapshot.id;
                }

                // Bot: status dot + name, one line, vertically aligned. The
                // selected bot also gets a check glyph before the name, so
                // "selected" is an icon + the filled radio, never colour alone;
                // the state is the dot + the state word in the next column.
                const float botWidth = table.nextColumn(columnIndex[kColBot]);
                const bool isSelected = context.selectedBotId == snapshot.id;
                const float dotWidth = ImGui::GetTextLineHeight() * 0.75f + 4.0f;
                statusDotSmall(botStateKind(snapshot.state),
                               botDisplayName(snapshot, context.hideJammerBotNames));
                ImGui::SameLine(0.0f, 4.0f);
                float nameBudget = botWidth - dotWidth;
                if (isSelected) {
                    const float checkWidth = ImGui::CalcTextSize(icon::Ok).x + 4.0f;
                    ImGui::TextUnformatted(icon::Ok);
                    ImGui::SameLine(0.0f, 4.0f);
                    nameBudget -= checkWidth;
                    if (ImGui::IsItemHovered()) {
                        setTooltip("Selected bot");
                    }
                }
                textEllipsized(botDisplayName(snapshot, context.hideJammerBotNames),
                               std::max(0.0f, nameBudget),
                               botStateKind(snapshot.state));

                // State: icon-as-dot and label on one line.
                const float stateWidth = table.nextColumn(columnIndex[kColState]);
                const float glyphWidth = ImGui::CalcTextSize(icon::Ok).x + 4.0f;
                statusDotSmall(botStateKind(snapshot.state), zephyr::bot::toString(snapshot.state));
                ImGui::SameLine(0.0f, 4.0f);
                textEllipsized(zephyr::bot::toString(snapshot.state),
                               std::max(0.0f, stateWidth - glyphWidth),
                               botStateKind(snapshot.state));

                table.textCell(columnIndex[kColWorld], botWorldLabel(snapshot), StatusKind::Idle);
                if (snapshot.hasLevel) {
                    table.textCell(columnIndex[kColLevel],
                                   std::to_string(snapshot.level));
                } else {
                    table.emptyCell(columnIndex[kColLevel]);
                }
                if (snapshot.hasMalady) {
                    table.textCell(columnIndex[kColMalady], "Yes", StatusKind::Warning);
                } else if (snapshot.hasLevel || snapshot.level > 0) {
                    table.textCell(columnIndex[kColMalady], "No", StatusKind::Idle);
                } else {
                    table.emptyCell(columnIndex[kColMalady]);
                }
                // "0 ms" is not a measurement, it is the absence of one: the
                // same "-" the other columns use keeps a stopped bot from
                // looking like a session with no latency.
                if (snapshot.pingMs == 0) {
                    table.emptyCell(columnIndex[kColPing]);
                } else {
                    table.textCell(columnIndex[kColPing], std::to_string(snapshot.pingMs) + " ms");
                }
                if (columnIndex[kColUptime] >= 0) {
                    if (online(snapshot.state)) {
                        table.textCell(columnIndex[kColUptime],
                                       formatDuration(snapshot.uptimeMs));
                    } else {
                        table.emptyCell(columnIndex[kColUptime]);
                    }
                }
                if (columnIndex[kColScript] >= 0) {
                    table.textCell(columnIndex[kColScript],
                                   snapshot.scriptName.empty() ? "-" : snapshot.scriptName,
                                   StatusKind::Idle);
                }

                // Proxy: the resolved link state, with an icon, a word and a
                // tooltip. Password is never in the status struct.
                if (columnIndex[kColProxy] >= 0) {
                    const float proxyWidth = table.nextColumn(columnIndex[kColProxy]);
                    const StatusKind kind = proxyKind(row.proxy.state);
                    const char* glyph = proxyGlyph(row.proxy.state);
                    const float proxyGlyphWidth = ImGui::CalcTextSize(glyph).x + 4.0f;
                    std::string label = zephyr::bot::toString(row.proxy.state);
                    if (row.proxy.state == zephyr::bot::ProxyLinkState::NotConnected) {
                        // The column is 108px: "Direct (not connected)" cut to
                        // "Direct (n..." and said nothing. The word says which
                        // path the next start will take; the tooltip carries
                        // the host and the "not connected" part.
                        label = row.proxy.host.empty() ? "Direct" : "Proxy";
                    }
                    ImGui::PushStyleColor(ImGuiCol_Text, statusColor(kind));
                    ImGui::TextUnformatted(glyph);
                    ImGui::PopStyleColor();
                    ImGui::SameLine(0.0f, 4.0f);
                    textEllipsized(label, std::max(0.0f, proxyWidth - proxyGlyphWidth), kind);
                    if (!row.proxy.host.empty()) {
                        const std::string tip =
                            (row.proxy.state == zephyr::bot::ProxyLinkState::NotConnected
                                 ? "Will connect through "
                                 : "All of this bot's traffic goes through ") +
                            row.proxy.host +
                            (row.proxy.detail.empty() ? "" : " -- " + row.proxy.detail);
                        setTooltip(tip);
                    } else {
                        setTooltip(
                            "No proxy: this bot's traffic leaves from this machine's address");
                    }
                }

                // Actions: connect/disconnect/reconnect, one per row.
                static_cast<void>(table.nextColumn(columnIndex[kColActions]));
                if (online(snapshot.state)) {
                    if (ImGui::SmallButton(icon::Stop)) {
                        setTooltip("Disconnect this bot");
                        const core::Status status = app.bots->stop(snapshot.id);
                        status_ = status.isOk() ? "Disconnected " + botDisplayName(snapshot, context.hideJammerBotNames)
                                                : status.error().toString();
                    }
                    ImGui::SameLine();
                    if (ImGui::SmallButton(icon::Refresh)) {
                        setTooltip("Reconnect this bot");
                        const core::Status status = reconnectBotAsync(app, snapshot.id);
                        status_ = status.isOk() ? "Reconnecting " + botDisplayName(snapshot, context.hideJammerBotNames)
                                                : status.error().toString();
                    }
                } else {
                    const bool busy = botIsBusy(snapshot.state);
                    ImGui::BeginDisabled(busy);
                    if (ImGui::SmallButton(icon::Run)) {
                        setTooltip("Connect this bot");
                        const core::Status status = startBotAsync(app, snapshot.id);
                        status_ = status.isOk() ? "Connecting " + botDisplayName(snapshot, context.hideJammerBotNames)
                                                : status.error().toString();
                    }
                    ImGui::EndDisabled();
                    if (ImGui::IsItemHovered() && busy) {
                        setTooltip(std::string("The bot is ") +
                                   zephyr::bot::toString(snapshot.state));
                    } else {
                        setTooltip("Connect this bot");
                    }
                }
            }
            ImGui::PopID();
        }
        table.end();
    }

    if (!status_.empty()) {
        ImGui::Separator();
        coloredText(status_, StatusKind::Idle);
    }
    endPanelPage();
}

void SwitchPanel::importDroppedFiles(PanelContext& context) {
    for (const std::string& path : context.droppedFiles) {
        std::string text;
        std::string error;
        if (!readTextFile(path, text, error)) {
            status_ = error;
            notify(error, StatusKind::Warning);
            continue;
        }
        importAccounts(context, text);
    }
}

void SwitchPanel::importFileDialog(PanelContext& context) {
    std::string path;
    if (!pickTextFile("Import accounts", path)) {
        return;
    }
    std::string text;
    std::string error;
    if (!readTextFile(path, text, error)) {
        status_ = error;
        notify(error, StatusKind::Warning);
        return;
    }
    importAccounts(context, text);
}

void SwitchPanel::importAccounts(PanelContext& context, const std::string& text) {
    core::AppContext& app = *context.app;
    const AccountFile parsed = parseAccountFile(text);
    size_t created = 0;
    size_t skipped = parsed.rejectedLines.size();
    std::string firstError;

    const auto fail = [&](const std::string& reason) {
        ++skipped;
        if (firstError.empty()) {
            firstError = reason;
        }
    };

    for (const FileAccount& account : parsed.accounts) {
        // The bot is named by its kind, never by what the file calls it: a
        // seller line carries a long email, and the fleet table has to stay
        // a sequence. Token lines become token_bot1, token_bot2, ...;
        // password lines become legacy1, legacy2, ... -- or google1,
        // google2, ... when the username is an email (a GrowID never has
        // an '@', so the shape names the kind). The counter starts at 1 and
        // skips names already in the fleet.
        const auto nextName = [&](const std::string& prefix) {
            for (uint32_t n = 1;; ++n) {
                const std::string candidate = prefix + std::to_string(n);
                if (app.bots->find(candidate) == nullptr) {
                    return candidate;
                }
            }
        };
        if (account.isToken()) {
            const std::string name = app.bots->uniqueTokenBotName();
            zephyr::bot::BotConfig config;
            config.name = name;
            const core::Result<uint32_t> id =
                app.bots->createFromToken(name, account.ltoken, config);
            if (!id.hasError()) {
                ++created;
            } else {
                fail(id.error().toString());
            }
            continue;
        }

        const bool google = account.username.find('@') != std::string::npos;
        const std::string name = nextName(google ? "google" : "legacy");
        zephyr::bot::BotConfig config;
        // The label is generated; the login identity stays the account's own.
        config.name = name;
        config.username = account.username;
        config.credentialKey = "bot." + account.username;
        // The password never enters bots.json; Bot::start reads it back from
        // SecureStorage by the credential key, exactly like the Bots form.
        const core::Status stored = app.secrets.store(config.credentialKey, account.password);
        if (!stored.isOk()) {
            fail(stored.error().toString());
            continue;
        }
        const core::Result<uint32_t> id = app.bots->create(config);
        if (!id.hasError()) {
            ++created;
        } else {
            fail(id.error().toString());
        }
    }

    if (created > 0) {
        static_cast<void>(app.bots->save());
    }
    std::string summary = created == 0 ? std::string("No accounts imported")
                                       : "Imported " + countLabel(created, "account");
    if (skipped > 0) {
        summary += " · " + std::to_string(skipped) + " skipped";
    }
    if (created > 0) {
        status_ = summary;
        notify(summary, StatusKind::Success);
    } else {
        status_ = firstError.empty() ? summary : summary + " · " + firstError;
        notify(status_, StatusKind::Warning);
    }
}

} // namespace zephyr::ui
