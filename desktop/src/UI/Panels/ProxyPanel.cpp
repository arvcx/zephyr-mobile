#include "UI/Panels/ProxyPanel.hpp"

#include "Bot/ProxyHealth.hpp"
#include "UI/UIChrome.hpp"
#include "UI/UITheme.hpp"
#include "UI/UIWidgets.hpp"
#include "UI/PanelSettings.hpp"

#include <algorithm>
#include <array>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <string>
#include <thread>
#include <utility>
#include <vector>

#include <imgui.h>

#ifndef NOMINMAX
#define NOMINMAX
#endif
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>

#include "Bot/BotManager.hpp"
#include "Bot/GrowtopiaAuthenticator.hpp"
#include "Bot/ProxyGeo.hpp"
#include "Bot/ProxyPool.hpp"
#include "Core/Application.hpp"
#include "Core/Logger.hpp"
#include "Network/EnetSocket.hpp"
#include "Game/Net/GrowtopiaLogin.hpp"
#include "UI/Components/DataTable.hpp"
#include "UI/UIIcons.hpp"
#include "UI/UINotify.hpp"

namespace zephyr::ui {

using zephyr::bot::ProxyEntry;

namespace {

constexpr const char* kSubsystem = "ui.proxy";

std::string countryName(const std::string& code) {
    if (code.size() != 2) return code;
    std::wstring location = L"en-" + std::wstring(code.begin(), code.end());
    wchar_t wideName[128] = {};
    if (GetLocaleInfoEx(location.c_str(), LOCALE_SENGLISHCOUNTRYNAME, wideName, 128) <= 0) {
        return code;
    }
    char utf8Name[384] = {};
    if (WideCharToMultiByte(CP_UTF8, 0, wideName, -1, utf8Name, 384, nullptr, nullptr) <= 0) {
        return code;
    }
    return utf8Name;
}

bool drawRegionFlag(ImTextureID texture, std::string_view country) {
    if (texture == ImTextureID_Invalid || country.size() != 2) return false;
    const int x = std::tolower(static_cast<unsigned char>(country[0])) - 'a';
    const int y = std::tolower(static_cast<unsigned char>(country[1])) - 'a';
    if (x < 0 || x >= 26 || y < 0 || y >= 26) return false;

    // The atlas indexes ISO codes by first letter across and second letter down.
    constexpr float tileWidth = 32.0f;
    constexpr float tileHeight = 24.0f;
    const ImVec2 uvMin((x * tileWidth + 0.5f) / (26 * tileWidth),
                       (y * tileHeight + 0.5f) / (26 * tileHeight));
    const ImVec2 uvMax(((x + 1) * tileWidth - 0.5f) / (26 * tileWidth),
                       ((y + 1) * tileHeight - 0.5f) / (26 * tileHeight));
    const float height = ImGui::GetTextLineHeight();
    ImGui::Image(ImTextureRef(texture), ImVec2(height * tileWidth / tileHeight, height),
                 uvMin, uvMax);
    return true;
}

/// A row's identity, and it has to include the user.
///
/// A pool routinely holds several accounts on one host and port -- that is what
/// a rotating proxy looks like -- so `host:port` collided for every entry from
/// the same provider. Every row's buttons then shared one ImGui ID, which makes
/// the second row's buttons unhoverable and prints "2 visible items with
/// conflicting ID!" over the page, and the row's probe state was read from
/// whichever entry wrote the cache first.
std::string keyOf(const ProxyEntry& entry) {
    return entry.host + ":" + std::to_string(entry.port) + ":" + entry.user;
}

/// A human "last check" value. Never a raw epoch: nobody reads 1.7e9.
std::string lastCheckText(const ProxyEntry& entry, int64_t nowUnix) {
    if (entry.lastCheckUnix == 0) {
        return "never";
    }
    const int64_t delta = nowUnix - entry.lastCheckUnix;
    if (delta < 0) {
        return "just now";
    }
    if (delta < 60) {
        return std::to_string(delta) + "s ago";
    }
    if (delta < 3600) {
        return std::to_string(delta / 60) + "m ago";
    }
    return std::to_string(delta / 3600) + "h ago";
}

/// A filled yellow circle in the warning colour: the GT column's "not
/// confirmed" mark. The red X (StatusKind::Error) read as a hard failure for
/// what is often just "not asked yet / did not answer this time", so the
/// column only ever uses green, yellow-circle and grey from here.
void warningCircle(const std::string& tooltip) {
    const Palette p = palette();
    const ImVec2 pos = ImGui::GetCursorScreenPos();
    const float centreY = pos.y + ImGui::GetTextLineHeight() * 0.5f;
    constexpr float kRadius = 4.0f;
    ImGui::GetWindowDrawList()->AddCircleFilled(
        ImVec2(pos.x + kRadius + 1.0f, centreY), kRadius,
        ImGui::ColorConvertFloat4ToU32(ImVec4(p.warning.x, p.warning.y, p.warning.z, 1.0f)), 16);
    ImGui::Dummy(ImVec2(kRadius * 2.0f + 3.0f, ImGui::GetTextLineHeight()));
    if (!tooltip.empty()) {
        setTooltip(tooltip);
    }
}

int64_t unixSecondsNow() {
    return std::chrono::duration_cast<std::chrono::seconds>(
               std::chrono::system_clock::now().time_since_epoch())
        .count();
}

} // namespace

ProxyPanel::RowProbe* ProxyPanel::probeFor(const std::string& key) {
    const std::lock_guard lock(probeMutex_);
    for (RowProbe& row : probes_) {
        if (row.key == key) {
            return &row;
        }
    }
    probes_.push_back(RowProbe{key, false, false, false, {}});
    return &probes_.back();
}

void ProxyPanel::setProbe(const std::string& key, bool pending, bool done, bool reachable,
                          const std::string& detail) {
    const std::lock_guard lock(probeMutex_);
    for (RowProbe& row : probes_) {
        if (row.key == key) {
            row.pending = pending;
            row.done = done;
            row.reachable = reachable;
            row.detail = detail;
            return;
        }
    }
    probes_.push_back(RowProbe{key, pending, done, reachable, detail});
}

bool ProxyPanel::isTesting(const std::string& key) const {
    const std::lock_guard lock(probeMutex_);
    for (const RowProbe& row : probes_) {
        if (row.key == key) {
            return row.pending;
        }
    }
    return false;
}

size_t ProxyPanel::testingCount() const {
    const std::lock_guard lock(probeMutex_);
    size_t count = 0;
    for (const RowProbe& row : probes_) {
        if (row.pending) {
            ++count;
        }
    }
    return count;
}

void ProxyPanel::draw(PanelContext& context, ImTextureID flags) {
    core::AppContext& app = *context.app;
    beginPanelPage("proxy", ImVec2(), ImGuiWindowFlags_NoScrollbar | ImGuiWindowFlags_NoScrollWithMouse);

    if (!settingsSeeded_) {
        // Whether the password column is revealed is a view preference, but it
        // is still a preference: read from the file once, so the table opens
        // the way it was left. It stays off by default either way.
        showPasswords_ = configBool(app, "ui.proxy_show_passwords", showPasswords_);
        settingsSeeded_ = true;
    }

    if (app.bots == nullptr) {
        emptyState("Proxy pool unavailable");
        endPanelPage();
        return;
    }

    importDroppedFiles(context);

    // Keep pool actions outside the scrollable table.
    const float footerHeight = ImGui::GetFrameHeightWithSpacing() + ImGui::GetTextLineHeightWithSpacing() + space(4);
    if (ImGui::BeginChild("##proxy_list", ImVec2(0.0f, -footerHeight), ImGuiChildFlags_None,
                          ImGuiWindowFlags_NoScrollbar | ImGuiWindowFlags_NoScrollWithMouse)) {
        drawTable(app, flags);
    }
    ImGui::EndChild();
    std::string count = countLabel(app.bots->proxyPool().entries().size(), "proxy", "proxies");
    if (!selectedProxies_.empty()) count += " · " + std::to_string(selectedProxies_.size()) + " selected";
    mutedText(count);

    bool openAddPopup = false;
    bool openSettings = false;
    if (beginToolbarRow("proxy_actions")) {
        if (actionButton(icon::Proxy, "Add", true,
                         "Add one proxy by hand", 0, 0.0f, ButtonVariant::Primary)) {
            showImport_ = false;
            openAddPopup = true;
        }
        ImGui::SameLine();
        if (actionButton(icon::Stop, "Remove", !selectedProxies_.empty())) {
            removeSelectedRequested_ = true;
        }
        ImGui::SameLine();
        if (actionButton(icon::New, "Paste list", true,
                         "Paste a host:port list", 0, 0.0f)) {
            showImport_ = true;
            openAddPopup = true;
        }
        ImGui::SameLine();
        if (actionButton(icon::New, "Load", true,
                         "Import host:port lines from a .txt. A file dropped on "
                         "this page is imported the same way.",
                         0, 0.0f)) {
            importFileDialog(app);
        }
        ImGui::SameLine();
        if (ImGui::Button("Save")) {
            const auto saved = app.bots->saveProxyPool();
            notify(saved.isOk() ? "Proxy pool saved" : saved.error().toString(),
                   saved.isOk() ? StatusKind::Success : StatusKind::Error);
        }
        ImGui::SameLine();
        const size_t testing = testingCount();
        if (actionButton(icon::Refresh, "Check proxies", testing == 0 && !app.bots->proxyPool().empty(),
                         "Fast parallel SOCKS5 authentication and UDP association checks. Full game testing is available in Maintenance.",
                         0, 0.0f)) {
            testAll(app);
        }
        if (testing > 0) {
            setTooltip("Testing " + countLabel(static_cast<uint64_t>(testing), "proxy") +
                       " — the Test buttons stay disabled until each one finishes.");
        }
        ImGui::SameLine();
        if (ImGui::Button("Settings")) openSettings = true;
        ImGui::SameLine();
        // Framed like the other actions in this row: a ghost button among
        // filled and framed ones reads as a different kind of thing, and it
        // is not - it opens the same kind of menu every other button opens.
        if (actionButton(icon::Wrench, "Maintenance", true,
                         "Pool cleanup and country lookup: remove dead or "
                         "shadowbanned proxies, or look up countries.",
                         0, 0.0f)) {
            ImGui::OpenPopup("##proxy_maintenance");
        }
        setTooltip("Remove dead or shadowbanned proxies, or look up countries.");
        // BeginPopup must share the toolbar child's ID stack with OpenPopup.
        if (ImGui::BeginPopup("##proxy_maintenance", ImGuiWindowFlags_NoMove)) {
            if (ImGui::MenuItem("Full game test (all)", nullptr, false, testingCount() == 0)) {
                testAll(app, false);
                ImGui::CloseCurrentPopup();
            }
            ImGui::Separator();
            if (ImGui::MenuItem("Remove dead")) {
                removeMatching(app, false);
                ImGui::CloseCurrentPopup();
            }
            setTooltip("Remove checked proxies that are down (failed checks or a "
                       "failed SOCKS5 handshake). Unprobed entries are kept.");
            if (ImGui::MenuItem("Remove shadowbanned")) {
                removeMatching(app, true);
                ImGui::CloseCurrentPopup();
            }
            setTooltip("Remove checked proxies that carry HTTP but whose exit IP "
                       "Growtopia does not answer (GT unreachable). Unprobed "
                       "entries are kept.");
            ImGui::Separator();
            if (ImGui::MenuItem("Look up countries")) {
                lookupMissingCountries(app);
                ImGui::CloseCurrentPopup();
            }
            setTooltip("Ask api.country.is where each proxy's address is, once per "
                       "entry, and cache the answer. Entries that already have a "
                       "country are left alone.");
            ImGui::EndPopup();
        }
    }
    endToolbarRow();
    if (openSettings) ImGui::OpenPopup("##proxy_settings");
    if (ImGui::BeginPopup("##proxy_settings", ImGuiWindowFlags_NoMove)) {
        drawPoolSettings(app);
        ImGui::EndPopup();
    }
    // OpenPopup and BeginPopupModal must share the same window ID stack.
    if (openAddPopup) ImGui::OpenPopup("Add proxy##proxy_add_modal");
    const ImVec2 viewportSize = ImGui::GetMainViewport()->WorkSize;
    const float dialogWidth = std::min(space(112), viewportSize.x - space(4));
    ImGui::SetNextWindowSizeConstraints(ImVec2(dialogWidth, 0.0f),
                                        ImVec2(dialogWidth, viewportSize.y - space(4)));
    ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(space(3), space(3)));
    if (ImGui::BeginPopupModal("Add proxy##proxy_add_modal", nullptr,
                               ImGuiWindowFlags_AlwaysAutoResize | ImGuiWindowFlags_NoMove)) {
        drawAdd(app);
        ImGui::Separator();
        const float closeWidth = space(20);
        ImGui::SetCursorPosX(ImGui::GetCursorPosX() +
                             std::max(0.0f, ImGui::GetContentRegionAvail().x - closeWidth));
        if (ImGui::Button("Close", ImVec2(closeWidth, 0.0f))) {
            ImGui::CloseCurrentPopup();
        }
        ImGui::EndPopup();
    }
    ImGui::PopStyleVar();
    endPanelPage();
}

void ProxyPanel::drawPoolSettings(core::AppContext& app) {
    bot::ProxyPool& pool = app.bots->proxyPool();
    ImGui::PushItemWidth(space(45));
    int limit = pool.botsPerProxy();
    // The stepper is styled like the rest of the form: the label on the left,
    // the value on the right. The stock ImGui control put its label after the
    // value and hid its step buttons until hover, so it read as a stray text
    // field in a page of framed controls.
    if (numberField("proxy_bots_per_proxy", "Bots per proxy", limit, 1, 64, 1)) {
        const int previous = pool.botsPerProxy();
        pool.setBotsPerProxy(limit);
        static_cast<void>(app.bots->saveProxyPool());
        const core::Status saved = app.config.save(app.configPath());
        if (!saved.isOk()) {
            pool.setBotsPerProxy(previous);
            static_cast<void>(app.bots->saveProxyPool());
            notify(saved.error().toString(), StatusKind::Error);
        }
    }
    setTooltip("Saves when changed. Applies to new automatic assignments.");


    if (toggleSwitch("proxy_show_passwords", "Show passwords", showPasswords_,
                     toggleSwitchWidth("Show passwords"))) {
        persistBool(app, "ui.proxy_show_passwords", showPasswords_);
    }
    ImGui::PopItemWidth();
}

void ProxyPanel::drawTable(core::AppContext& app, ImTextureID flags) {
    bot::ProxyPool& pool = app.bots->proxyPool();
    const std::vector<ProxyEntry> entries = pool.entries();
    const std::vector<bot::BotSnapshot> bots = app.bots->snapshots();
    const int64_t nowUnix = unixSecondsNow();

    mutedText("Pool proxies are assigned on Start/Reconnect. Bots already online keep their current connection until reconnected.", true);
    searchInput("proxy_filter", poolFilter_, "Search proxies");

    if (entries.empty()) {
        selectedProxies_.clear();
        removeSelectedRequested_ = false;
        emptyState("No proxies configured", {}, icon::Proxy);
        return;
    }

    // Country lookup: on demand, never on a timer. It is the only column whose
    // value comes from a third party, so the user starts it (maintenance row
    // above) and the answer is cached in the pool file -- one request per
    // entry, not one per interval.
    // Saved once, on the frame that notices the lookup finished, rather than from
    // the worker that produced it: the pool file is written by the frame thread.
    if (geoDirty_.exchange(false)) {
        static_cast<void>(app.bots->saveProxyPool());
        static_cast<void>(app.saveAll());
    }
    const int failed = geoFailed_.exchange(0);
    if (failed > 0) {
        geoMessage_ = countLabel(static_cast<uint64_t>(failed), "lookup") +
                      " got no answer; those cells stay empty rather than guessed.";
    }
    if (!geoMessage_.empty()) {
        mutedText(geoMessage_);
    }

    const ImGuiStyle& style = ImGui::GetStyle();
    const float available = ImGui::GetContentRegionAvail().x - style.ScrollbarSize;
    const float cellPadding = 2.0f * style.CellPadding.x;
    const float sortWidth = ImGui::CalcTextSize(icon::CaretDown).x + 4.0f;
    const auto columnWidth = [&](const char* label, float contentWidth = 0.0f,
                                 bool sortable = false) {
        const float headerWidth = ImGui::CalcTextSize(label).x + (sortable ? sortWidth : 0.0f);
        return std::ceil(std::max(contentWidth, headerWidth) + cellPadding);
    };
    const auto textWidth = [](const char* text) { return ImGui::CalcTextSize(text).x; };

    const float testWidth = std::ceil(textWidth("Test") + 2.0f * style.FramePadding.x);
    const float removeWidth = std::ceil(textWidth("Remove") + 2.0f * style.FramePadding.x);
    const float actionsWidth = testWidth + style.ItemSpacing.x + removeWidth;
    const float portWidth = columnWidth("Port", textWidth("65535"), true);
    const float regionWidth = columnWidth("Region",
                                         ImGui::GetTextLineHeight() * 4.0f / 3.0f +
                                             space(1) + textWidth("WW"), true);
    const float countWidth = columnWidth("Count", textWidth("9999"), true);
    const float socksWidth = columnWidth("SOCKS5");
    const float httpWidth = columnWidth("HTTP");
    const float udpWidth = columnWidth("UDP");
    const float gtWidth = columnWidth("GT");
    const float userWidth = columnWidth("Username", space(44), true);
    const float passwordWidth = columnWidth("Password", textWidth("not stored"));
    const float latencyWidth = columnWidth("Latency", textWidth("99999 ms"), true);
    const float lastCheckWidth = columnWidth("Last check", textWidth("9999m ago"), true);
    const float hostWidth = columnWidth("IP Address", space(34), true);

    // WidthFixed is the width inside the cell. The table adds horizontal
    // padding on top of it, even for the stretch column and action buttons.
    const float coreWidth = hostWidth + portWidth + regionWidth + countWidth + socksWidth +
                            httpWidth + udpWidth + gtWidth + actionsWidth + 9.0f * cellPadding;
    const bool compactChecks = coreWidth > available;
    const float checksWidth = columnWidth("Checks", ImGui::GetFontSize() * 3.0f);
    const float baseWidth = compactChecks
        ? coreWidth - socksWidth - httpWidth - udpWidth - 2.0f * cellPadding + checksWidth
        : coreWidth;
    const float credentialsWidth = userWidth + passwordWidth + 2.0f * cellPadding;
    const bool showCredentials = baseWidth + credentialsWidth <= available;
    const bool showTimings = showCredentials &&
        baseWidth + credentialsWidth + latencyWidth + lastCheckWidth + 2.0f * cellPadding <= available;

    std::vector<TableColumn> columns;
    auto addCol = [&columns](const char* label, float width, bool stretch, bool sortable,
                             bool rightAlign, bool hiddenLabel, const char* tip) {
        columns.push_back(TableColumn{label, width, stretch, sortable, rightAlign, hiddenLabel, tip});
        return static_cast<int>(columns.size()) - 1;
    };

    const int cHost = addCol("IP Address", 0.0f, true, true, false, false, "Proxy address");
    const int cPort = addCol("Port", portWidth, false, true, true, false, "Proxy port");
    const int cUser = showCredentials
                          ? addCol("Username", userWidth, false, true, false, false, "User, if any")
                          : -1;
    const int cPassword =
        showCredentials
            ? addCol("Password", passwordWidth, false, false, false, false,
                     "The stored password, from the Windows credential store. Never written to "
                     "the pool file")
            : -1;
    const int cCountry = addCol("Region", regionWidth, false, true, false, false,
                                "Where the proxy's address is, from an on-demand lookup");
    const int cCount = addCol("Count", countWidth, false, true, true, false, "Bots assigned to this endpoint");
    const int cSocks5 = addCol(compactChecks ? "Checks" : "SOCKS5",
                               compactChecks ? checksWidth : socksWidth, false, false, false, false,
                               compactChecks ? "SOCKS5 / HTTP / UDP" : "SOCKS5 handshake");
    const int cHttp = compactChecks ? -1 : addCol("HTTP", httpWidth, false, false, false, false,
                             "HTTP(S) through the proxy: cyan when an HTTPS request returned");
    const int cUdp = compactChecks ? -1 : addCol("UDP", udpWidth, false, false, false, false,
                            "UDP ASSOCIATE: cyan when the proxy can carry the game's UDP. "
                            "Without it the proxy cannot run a bot at all");
    const int cGt = addCol("GT", gtWidth, false, false, false, false,
                           "Growtopia accepts this exit IP: cyan when the server answers it");
    const int cLatency = showTimings ? addCol("Latency", latencyWidth, false, true, true, false,
                                              "Round trip of the last check")
                                     : -1;
    const int cLastCheck = showTimings
                               ? addCol("Last check", lastCheckWidth, false, true, false, false,
                                        "When it was last checked")
                               : -1;
    const int cActions = addCol("##actions", actionsWidth, false, false, false, true, "");

    std::string tableId = "##proxypool";
    tableId += compactChecks ? "_checks" : "_separate";
    tableId += showCredentials ? "_credentials" : "_compact";
    tableId += showTimings ? "_timings" : "_no_timings";
    DataTable table(tableId.c_str(), std::move(columns),
                    ImGuiTableFlags_BordersInnerH | ImGuiTableFlags_RowBg | ImGuiTableFlags_ScrollY,
                    DataTable::ColumnLayout::Fixed);

    // Sorted before begin(); the header click happened last frame.
    std::vector<ProxyEntry> rows = entries;
    if (!poolFilter_.empty()) {
        std::string needle = poolFilter_;
        std::transform(needle.begin(), needle.end(), needle.begin(),
                       [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
        const auto lower = [](std::string text) {
            std::transform(text.begin(), text.end(), text.begin(), [](unsigned char c) {
                return static_cast<char>(std::tolower(c));
            });
            return text;
        };
        std::erase_if(rows, [&](const ProxyEntry& entry) {
            return lower(entry.host).find(needle) == std::string::npos &&
                   lower(entry.user).find(needle) == std::string::npos &&
                   lower(entry.country).find(needle) == std::string::npos;
        });
    }
    std::unordered_set<std::string> currentKeys;
    for (const auto& entry : entries) currentKeys.insert(keyOf(entry));
    std::erase_if(selectedProxies_, [&](const std::string& key) { return !currentKeys.contains(key); });
    const auto& io = ImGui::GetIO();
    const bool shortcuts = ImGui::IsWindowFocused(ImGuiFocusedFlags_RootAndChildWindows) &&
        !io.WantTextInput && !ImGui::IsAnyItemActive() &&
        !ImGui::IsPopupOpen("", ImGuiPopupFlags_AnyPopupId | ImGuiPopupFlags_AnyPopupLevel);
    if (shortcuts && io.KeyCtrl && ImGui::IsKeyPressed(ImGuiKey_A, false)) {
        selectedProxies_ = currentKeys;
    }
    if (std::exchange(removeSelectedRequested_, false) ||
        (shortcuts && ImGui::IsKeyPressed(ImGuiKey_Delete, false))) {
        pendingRemove_.clear();
        for (const auto& entry : entries) {
            if (selectedProxies_.contains(keyOf(entry))) pendingRemove_.push_back(entry);
        }
        if (!pendingRemove_.empty()) confirmRemoveOpen_ = true;
    }
    const auto countFor = [&](const ProxyEntry& entry) {
        const std::string endpoint = entry.host + ':' + std::to_string(entry.port);
        return std::count_if(bots.begin(), bots.end(), [&](const bot::BotSnapshot& bot) {
            return bot.proxy == endpoint;
        });
    };
    if (table.sortedColumn() >= 0) {
        const int column = table.sortedColumn();
        const bool asc = table.ascending();
        std::stable_sort(rows.begin(), rows.end(),
                         [&](const ProxyEntry& a, const ProxyEntry& b) {
                             if (column == cHost) return asc ? a.host < b.host : a.host > b.host;
                             if (column == cPort) return asc ? a.port < b.port : a.port > b.port;
                             if (column == cUser)
                                 return asc ? a.user < b.user : a.user > b.user;
                             if (column == cCountry)
                                 return asc ? a.country < b.country : a.country > b.country;
                             if (column == cCount) {
                                 const auto ca = countFor(a);
                                 const auto cb = countFor(b);
                                 return asc ? ca < cb : ca > cb;
                             }
                             if (column == cLatency)
                                 return asc ? a.latencyMs < b.latencyMs : a.latencyMs > b.latencyMs;
                             if (column == cLastCheck)
                                 return asc ? a.lastCheckUnix < b.lastCheckUnix
                                            : a.lastCheckUnix > b.lastCheckUnix;
                             return false;
                         });
    }

    // Explicit height so the table's own ScrollY engages: a (0,0) table with
    // ScrollY sizes to its full content, so rows past the window are clipped
    // with no scrollbar. Reserve space for the down-entry warnings drawn
    // after table.end() (capped, so a long down list cannot eat the table),
    // and floor the height at a header plus a few rows so it never inverts.
    const float lineHeight = ImGui::GetTextLineHeightWithSpacing();
    const float tableHeight = std::max(lineHeight * 2.0f, ImGui::GetContentRegionAvail().y);

    if (table.begin(ImVec2(0.0f, tableHeight))) {
        for (const ProxyEntry& entry : rows) {
            if (!table.nextRow()) {
                continue;
            }
            const std::string key = keyOf(entry);

            const float hostSpace = table.nextColumn(cHost);
            ImGui::PushID(key.c_str());
            const std::string address = ellipsize(entry.host, hostSpace);
            const bool selected = selectedProxies_.contains(key);
            if (ImGui::Selectable((address + "###select_proxy").c_str(), selected,
                                  ImGuiSelectableFlags_SpanAllColumns | ImGuiSelectableFlags_AllowOverlap)) {
                if (!io.KeyCtrl) selectedProxies_.clear();
                if (io.KeyCtrl && selected) selectedProxies_.erase(key);
                else selectedProxies_.insert(key);
            }
            ImGui::PopID();
            if (!showCredentials) {
                // The credentials columns are not on screen at this width, so the
                // row still says whose proxy it is on hover. The host itself is
                // in the text so a truncated address does not lose its full
                // value behind the user note.
                setTooltip(entry.host + (entry.user.empty() ? std::string("\nno authentication")
                                                            : "\nuser " + entry.user));
            }
            table.numberCell(cPort, std::to_string(entry.port));
            if (cUser >= 0) {
                if (entry.user.empty()) {
                    table.emptyCell(cUser, "none");
                } else {
                    table.textCell(cUser, entry.user);
                }
            }

            // Password: from SecureStorage, cached per credential key. Shown
            // because the reference table shows it and a pool of fifty entries is
            // unusable if the only way to check one is to log in and watch.
            if (cPassword >= 0) {
                if (entry.credentialKey.empty()) {
                    table.emptyCell(cPassword, "none");
                } else {
                    const std::string password = passwordFor(app, entry);
                    if (password.empty()) {
                        table.emptyCell(cPassword, "not stored");
                    } else {
                        table.textCell(cPassword, showPasswords_ ? password : "hidden");
                    }
                }
            }

            // Country: cached pool data from the on-demand lookup. An entry that
            // has not been looked up shows an empty cell, not a guess.
            if (!entry.country.empty()) {
                static_cast<void>(table.nextColumn(cCountry));
                ImGui::BeginGroup();
                if (drawRegionFlag(flags, entry.country)) ImGui::SameLine(0.0f, space(1));
                ImGui::TextUnformatted(entry.country.c_str());
                ImGui::EndGroup();
                setTooltip(countryName(entry.country));
            } else if (geoInFlight(key)) {
                table.emptyCell(cCountry, "...");
            } else {
                table.emptyCell(cCountry, "-");
            }

            const auto assigned = countFor(entry);
            if (assigned == 0) {
                table.emptyCell(cCount, "0");
            } else {
                table.numberCell(cCount, std::to_string(assigned));
            }

            // Socks5: alive? A dot -- cyan up, red down, grey unchecked.
            (void)table.nextColumn(cSocks5);
            if (!entry.probed) {
                statusDotSmall(StatusKind::Running, "Not checked yet");
            } else if (entry.tcpOk) {
                statusDotSmall(StatusKind::Success, "SOCKS5 handshake OK");
            } else {
                statusDotSmall(StatusKind::Warning, "SOCKS5 handshake failed");
            }

            // HTTP: did an HTTPS request through the proxy actually return? Not a
            // statement about the HTTP proxy protocol -- Zephyr speaks SOCKS5
            // only -- but that the tunnel forwards application data.
            if (compactChecks) ImGui::SameLine(0.0f, space(1));
            else (void)table.nextColumn(cHttp);
            if (!entry.probed || entry.quickChecked) {
                statusDotSmall(StatusKind::Running, "Not checked yet");
            } else if (entry.httpOk) {
                statusDotSmall(StatusKind::Success, "carries HTTP(S)");
            } else {
                statusDotSmall(StatusKind::Warning, "HTTP(S) did not go through");
            }

            // UDP: can it carry the game?
            if (compactChecks) ImGui::SameLine(0.0f, space(1));
            else (void)table.nextColumn(cUdp);
            if (!entry.probed) {
                statusDotSmall(StatusKind::Running, "Not checked yet");
            } else if (entry.udpCapable) {
                statusDotSmall(StatusKind::Success, "UDP ASSOCIATE granted");
            } else {
                statusDotSmall(StatusKind::Warning, "UDP round-trip not confirmed; use Test for GT");
            }

            // GT is green only after a game ServerHello. The web check
            // cannot prove that the UDP game route works.
            {
                const std::lock_guard lock(probeMutex_);
                const RowProbe* probe = nullptr;
                for (const RowProbe& row : probes_) {
                    if (row.key == key) {
                        probe = &row;
                        break;
                    }
                }
                (void)table.nextColumn(cGt);
                if (probe != nullptr && probe->pending) {
                    statusDotSmall(StatusKind::Warning, "testing...");
                } else if (entry.quickChecked) {
                    statusDotSmall(StatusKind::Running, "Quick check only; game reachability not tested");
                } else if (probe != nullptr && probe->done) {
                    if (probe->reachable) {
                        statusDotSmall(StatusKind::Success, probe->detail);
                    } else {
                        warningCircle(probe->detail.empty() ? "GT test did not confirm a response"
                                                            : probe->detail);
                    }
                } else if (!entry.probed) {
                    statusDotSmall(StatusKind::Running, "Not checked yet");
                } else if (entry.gtProbed && entry.gtReachable) {
                    statusDotSmall(StatusKind::Success, "game server answered (ServerHello)");
                } else if (entry.gtProbed) {
                    warningCircle("game server did not answer through this proxy");
                } else if (entry.gtReachableNow) {
                    statusDotSmall(StatusKind::Warning,
                                   "Growtopia web reached; game UDP untested. Press Test.");
                } else if (entry.httpOk) {
                    statusDotSmall(StatusKind::Warning,
                                   "HTTP works, but GT server_data was not confirmed. "
                                   "A timeout, host block, or proxy restriction can cause this; "
                                   "press Test for a detailed check.");
                } else {
                    warningCircle("not checked yet");
                }
            }

            if (cLatency >= 0) {
                if (!entry.probed || entry.latencyMs == 0) {
                    table.emptyCell(cLatency, "-");
                } else {
                    table.numberCell(cLatency, std::to_string(entry.latencyMs) + " ms");
                }
            }
            if (cLastCheck >= 0) {
                table.textCell(cLastCheck, lastCheckText(entry, nowUnix));
            }

            // The default test does not open a game session or request geo data.
            (void)table.nextColumn(cActions);
            const bool testingNow = isTesting(key);
            ImGui::PushID(key.c_str());
            ImGui::BeginDisabled(testingNow);
            // While testing the label is hidden: only the spinner arc below
            // shows, so the button reads as one clean loading mark.
            if (ImGui::Button(testingNow ? "##test" : "Test##test", ImVec2(testWidth, 0.0f))) {
                const std::string password =
                    entry.credentialKey.empty() ? std::string() : passwordFor(app, entry);
                setProbe(key, true, false, false, "testing");
                startGtProbe(app, entry, password);
            }
            ImGui::EndDisabled();
            if (testingNow) {
                // A rotating arc over the button, the same shape LoginView's
                // busy button draws: a faint full track plus a phase-driven
                // arc. The button is disabled above, so the spin is the only
                // thing that moves while the probe runs.
                const ImVec2 itemMin = ImGui::GetItemRectMin();
                const ImVec2 itemMax = ImGui::GetItemRectMax();
                const ImVec2 center{ (itemMin.x + itemMax.x) * 0.5f, (itemMin.y + itemMax.y) * 0.5f };
                constexpr float kTwoPi = 6.2831855f;
                const float phase = std::fmod(static_cast<float>(ImGui::GetTime()) * 3.5f, kTwoPi);
                ImDrawList* draw = ImGui::GetWindowDrawList();
                const ImU32 track =
                    ImGui::ColorConvertFloat4ToU32(ImGui::GetStyleColorVec4(ImGuiCol_Text));
                draw->PathArcTo(center, 6.0f, 0.0f, kTwoPi, 24);
                draw->PathStroke((track & 0x00FFFFFFu) | (0x40u << 24), 0, 1.5f);
                draw->PathArcTo(center, 6.0f, phase, phase + 2.8f, 16);
                draw->PathStroke(track, 0, 2.0f);
            }
            setTooltip("Fast SOCKS5 authentication and UDP association check. Maintenance > Full game test also checks HTTP and ServerHello.");
            ImGui::SameLine();
            if (ImGui::Button("Remove", ImVec2(removeWidth, 0.0f))) {
                // Asks first: a pool entry can be the only thing keeping a live
                // bot from leaving through this machine's own address.
                pendingRemove_ = {entry};
                confirmRemoveOpen_ = true;
            }
            ImGui::PopID();
        }
    }
    table.end();

    const auto removalCount = pendingRemove_.size();
    const std::string removeLabel = removalCount == 1 ? pendingRemove_.front().describe()
        : countLabel(removalCount, "proxy", "proxies");
    if (confirmAction("proxy_remove", confirmRemoveOpen_,
                      removalCount == 1 ? "Remove proxy?" : "Remove proxies?",
                      removeLabel + " will be removed from the pool.",
                      "Remove")) {
        // Persist immediately, the same two writes the Save button makes.
        // Without this the removal only lived in memory: the pool reloads from
        // `proxy.pool` on the next start and the entry the user just deleted
        // came back.
        for (const auto& entry : pendingRemove_) {
            app.bots->removeProxy(entry.host, entry.port, entry.user);
            selectedProxies_.erase(keyOf(entry));
        }
        core::Status saved = app.bots->saveProxyPool();
        if (saved.isOk()) saved = app.saveAll();
        if (saved.isOk()) {
            notify(removeLabel + " removed", StatusKind::Success);
        } else {
            notify("Could not save the proxy pool: " + saved.error().toString(),
                   StatusKind::Error);
        }
        pendingRemove_.clear();
    }

}

void ProxyPanel::drawAdd(core::AppContext& app) {
    if (showImport_) {
        mutedText("One host:port[:user[:password]] per line.", true);
        textArea("proxy_paste_list", quickEntry_, ImVec2(-1.0f, ImGui::GetTextLineHeightWithSpacing() * 6.0f));
    } else {
        textField("proxy_quick_entry", quickEntry_, "host:port[:user[:password]]", 0,
                  ImGui::GetContentRegionAvail().x);
    }
    if (actionButton("", showImport_ ? "Import proxies" : "Add proxy", !quickEntry_.empty(),
                     nullptr, 0, ImGui::GetContentRegionAvail().x, ButtonVariant::Primary)) {
        if (importPoolText(app, quickEntry_, importMessage_)) quickEntry_.clear();
    }
    if (!importMessage_.empty()) mutedText(importMessage_, true);
}

bool ProxyPanel::importPoolText(core::AppContext& app, const std::string& text,
                                std::string& message) {
    bot::ProxyPool& pool = app.bots->proxyPool();
    std::vector<std::pair<std::string, std::string>> passwords;
    const auto added = pool.importText(text, &passwords);
    if (added.hasError()) {
        message = added.error().toString();
        return false;
    }
    for (const auto& [credentialKey, password] : passwords) {
        static_cast<void>(app.secrets.store(credentialKey, password));
    }
    static_cast<void>(app.bots->saveProxyPool());
    static_cast<void>(app.saveAll());
    // Same reason as the Add button: an imported entry may carry a password
    // that differs from the cached one.
    passwords_.clear();
    message = added.value() == 0
                  ? std::string("No new proxies; the pool already has them")
                  : "Imported " + countLabel(added.value(), "entry", "entries");
    return true;
}

void ProxyPanel::importDroppedFiles(PanelContext& context) {
    if (context.droppedFiles.empty() || context.app == nullptr || context.app->bots == nullptr) {
        return;
    }
    core::AppContext& app = *context.app;
    for (const std::string& path : context.droppedFiles) {
        std::string text;
        std::string error;
        if (!readTextFile(path, text, error)) {
            notify(error, StatusKind::Warning);
            continue;
        }
        std::string message;
        const bool imported = importPoolText(app, text, message);
        importMessage_ = message;
        notify(message, imported ? StatusKind::Success : StatusKind::Error);
    }
}

void ProxyPanel::importFileDialog(core::AppContext& app) {
    std::string path;
    if (!pickTextFile("Import proxies", path)) {
        return;
    }
    std::string text;
    std::string error;
    if (!readTextFile(path, text, error)) {
        notify(error, StatusKind::Warning);
        return;
    }
    std::string message;
    const bool imported = importPoolText(app, text, message);
    importMessage_ = message;
    notify(message, imported ? StatusKind::Success : StatusKind::Error);
}

void ProxyPanel::startGtProbe(core::AppContext& app, const ProxyEntry& entry,
                              const std::string& password, bool fast) {
    const std::string key = keyOf(entry);
    auto manager = app.bots;
    const core::Status scheduled = app.tasks.submit([this, manager, entry, password, fast] {
        const auto health = fast ? bot::checkProxyFast(entry, password) : bot::checkProxy(entry, password);
        if(fast)finishQuickProbe(*manager,entry,health,password);
        else finishGtProbe(*manager, entry, health, password);
    });

    if (!scheduled.isOk()) {
        setProbe(key, false, true, false, "could not schedule the test: " +
                                              scheduled.error().toString());
    }
}

void ProxyPanel::finishQuickProbe(bot::BotManager& manager, const ProxyEntry& entry,
                                 const bot::ProxyCheckOutcome& health, const std::string& password) {
    net::Socks5Options options;
    options.host=entry.host; options.port=entry.port; options.username=entry.user; options.password=password;
    manager.recordProxyCheck(options, health);
    manager.proxyPool().recordQuickCheck(health);
    // A quick pass must not paint the separate GT/ServerHello column green.
    setProbe(keyOf(entry),false,false,false,health.detail);
}

void ProxyPanel::finishGtProbe(bot::BotManager& manager, const bot::ProxyEntry& entry,
                               const bot::ProxyCheckOutcome& health,
                               const std::string& password) {
    const std::string key = keyOf(entry);
    net::Socks5Options options;
    options.host = entry.host;
    options.port = entry.port;
    options.username = entry.user;
    options.password = password;
    auto& pool = manager.proxyPool();
    manager.recordProxyCheck(options, health);
    // Fast on purpose: the whole GT test is this leg plus the ENet hello wait
    // below, so a slow-but-healthy proxy should still answer inside this. A
    // proxy that cannot answer SOCKS5 in 2.5 s cannot carry a login either --
    // the first handshake of start() would spend the same wait anyway.
    options.timeoutMs = 2500;
    pool.recordCheck(health.host, health.port, health.user, health.tcpOk, health.udpOk,
                     health.latencyMs, unixSecondsNow(), health.httpOk, health.gtOk);
    // The UDP check targets a public STUN service, which some
    // otherwise usable proxies block. A failed STUN round-trip must not
    // prevent the definitive Growtopia ENet test below.
    if (!health.tcpOk || !health.gtOk) {
        pool.recordGtProbe(entry.host, entry.port, entry.user, false);
        setProbe(key, false, true, false,
                 health.detail.empty() ? "Proxy path did not pass every check" : health.detail);
        return;
    }
    // The full path a bot takes, but stopping at the first server packet:
    // server_data through the proxy, ENet's SOCKS5 UDP transport to the
    // game host, then wait for the server's ServerHello. A
    // ServerHello is the server actually answering THIS proxy's exit IP --
    // which is what "can I log in through this proxy" really means. Merely
    // getting server_data back proves the IP reaches Growtopia's web tier; a
    // shadowbanned exit can still 403 the login later, so this goes further.
    // On demand only: doing it for a whole pool on a timer is the burst-login
    // pattern the login gate (5.11) exists to avoid.
    // checkProxy already paid for server_data (gtServer/gtPort); reuse it
    // instead of fetching again (saves ~15-30 s). Fall back to a fresh
    // fetch only when checkProxy did not carry a parsed server/port.
    std::string gtServer = health.gtServer;
    uint16_t gtPort = health.gtPort;
    if (gtServer.empty() || gtPort == 0) {
        zephyr::bot::GrowtopiaAuthenticator auth;
        auth.setProxy(options);
        const auto server = auth.fetchServerDataWithFallback();
        if (server.hasError()) {
            pool.recordGtProbe(entry.host, entry.port, entry.user, false);
            setProbe(key, false, true, false, "no server_data: " + server.error().toString());
            return;
        }
        if (!server.value().usable()) {
            pool.recordGtProbe(entry.host, entry.port, entry.user, false);
            setProbe(key, false, true, false, "server_data named no usable server");
            return;
        }
        gtServer = server.value().server;
        gtPort = server.value().port;
    }

    const net::Endpoint destination{gtServer, gtPort};
    net::EnetSocket game;
    game.setSocks5Proxy(options);
    net::SocketOptions socketOptions;
    // ServerHello arrives ~1-2 s after connect on a healthy exit; 3 s
    // connect + 4 s hello wait caps this leg at ~7 s.
    socketOptions.connectTimeoutMs = 3000;
    const core::Status connected = game.connect(destination, socketOptions);
    if (!connected.isOk()) {
        pool.recordGtProbe(entry.host, entry.port, entry.user, false);
        setProbe(key, false, true, false, "enet connect: " + connected.error().toString());
        return;
    }

    // Wait for the server's first packet. ENet's own connect/verify runs
    // inside service(); the ServerHello is the first application datagram.
    bool hello = false;
    std::array<uint8_t, 2048> buffer{};
    const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(4);
    while (std::chrono::steady_clock::now() < deadline) {
        game.service();
        for (;;) {
            const auto read = game.receive(buffer);
            if (read.hasError() || read.value() == 0) {
                break;
            }
            // The outer frame is a bare u32 message type; 1 is ServerHello.
            if (read.value() >= 4 && buffer[0] == 1) {
                hello = true;
                break;
            }
        }
        if (hello) {
            break;
        }
        std::this_thread::sleep_for(std::chrono::milliseconds(20));
    }

    game.close();
    if (hello) {
        // A real ServerHello proves that UDP reached the game even when
        // the separate public STUN probe was filtered.
        auto verified = health;
        verified.tcpOk = verified.udpOk = verified.gtOk = true;
        manager.recordProxyCheck(options, verified);
        pool.recordCheck(entry.host, entry.port, entry.user, true, true,
                         health.latencyMs, unixSecondsNow(), true, true);
        pool.recordGtProbe(entry.host, entry.port, entry.user, true);
        setProbe(key, false, true, true,
                 "server greeted the proxy (ServerHello from " + gtServer + ")");
    } else {
        pool.recordGtProbe(entry.host, entry.port, entry.user, false);
        setProbe(key, false, true, false,
                 "no ServerHello via " + gtServer +
                     " (UDP may be filtered, or the game server did not answer)");
    }
}

std::string ProxyPanel::passwordFor(core::AppContext& app, const bot::ProxyEntry& entry) {
    const auto cached = passwords_.find(entry.credentialKey);
    if (cached != passwords_.end()) {
        return cached->second;
    }
    std::string password;
    const auto stored = app.secrets.load(entry.credentialKey);
    if (stored.hasValue()) {
        password = stored.value();
    }
    passwords_.emplace(entry.credentialKey, password);
    return password;
}

bool ProxyPanel::geoInFlight(const std::string& key) const {
    const std::lock_guard lock(geoMutex_);
    return std::find(geoPending_.begin(), geoPending_.end(), key) != geoPending_.end();
}

void ProxyPanel::startCountryLookup(core::AppContext& app, const bot::ProxyEntry& entry) {
    const std::string key = keyOf(entry);
    {
        const std::lock_guard lock(geoMutex_);
        if (std::find(geoPending_.begin(), geoPending_.end(), key) != geoPending_.end()) {
            return;
        }
        geoPending_.push_back(key);
    }

    // The pool and `this` both outlive the worker: the pool belongs to the shared
    // BotManager, whose task pool is drained before anything is destroyed, and the
    // panel belongs to the UI manager. The manual test captures the pool for
    // the same reason.
    bot::ProxyPool* pool = &app.bots->proxyPool();
    const std::string host = entry.host;
    const uint16_t port = entry.port;
    const core::Status scheduled = app.tasks.submit([this, pool, host, port, key] {
        const core::Result<std::string> code = bot::lookupCountry(host);
        if (code.hasValue()) {
            pool->recordCountry(host, port, code.value());
            // Saved by the frame that notices, not from here: the pool file is
            // written on the frame thread.
            geoDirty_.store(true);
        } else {
            geoFailed_.fetch_add(1);
            LUM_DEBUG(kSubsystem, "country lookup for %s failed: %s", key.c_str(),
                      code.error().toString().c_str());
        }
        const std::lock_guard lock(geoMutex_);
        geoPending_.erase(std::remove(geoPending_.begin(), geoPending_.end(), key),
                          geoPending_.end());
    });
    if (!scheduled.isOk()) {
        const std::lock_guard lock(geoMutex_);
        geoPending_.erase(std::remove(geoPending_.begin(), geoPending_.end(), key),
                          geoPending_.end());
        geoMessage_ = "could not schedule the lookup: " + scheduled.error().toString();
    }
}

void ProxyPanel::lookupMissingCountries(core::AppContext& app) {
    for (const bot::ProxyEntry& entry : app.bots->proxyPool().entries()) {
        if (entry.country.empty()) {
            startCountryLookup(app, entry);
        }
    }
}

void ProxyPanel::testAll(core::AppContext& app, bool fast) {
    // Resolve passwords here: passwordFor touches the panel's cache, which is
    // not thread-safe, so workers must not read it. Everything below that
    // touches pool/probe state locks internally, so the fan-out is safe.
    std::vector<bot::ProxyEntry> entries;
    std::vector<std::string> passwords;
    for (const bot::ProxyEntry& entry : app.bots->proxyPool().entries()) {
        const std::string key = keyOf(entry);
        if (isTesting(key)) {
            continue; // already running from a row press; never double-schedule
        }
        passwords.push_back(
            entry.credentialKey.empty() ? std::string() : passwordFor(app, entry));
        entries.push_back(entry);
        setProbe(key, true, false, false, "testing");
        if (!fast && entry.country.empty()) {
            startCountryLookup(app, entry);
        }
    }
    if (entries.empty()) {
        return;
    }
    const size_t maxConcurrent = static_cast<size_t>(std::clamp<int>(
        static_cast<int>(app.config.getInt("proxy.health_max_concurrent",
                                           static_cast<int64_t>(fast ? 16 : bot::kDefaultMaxConcurrent))),
        1, 32));
    auto manager = app.bots;
    // One task slot, N-way fan-out inside: the shared task pool has only a
    // handful of workers, so a task per entry serialised Test All behind
    // that queue. checkAllParallel's workers hold one of maxConcurrent slots
    // and finishGtProbe runs on them, so ENet legs parallelise too. Still
    // on-demand only: nothing here is scheduled on a timer.
    const core::Status scheduled = app.tasks.submit(
        [this, manager, entries, passwords, maxConcurrent, fast] {
            static_cast<void>(bot::checkAllParallel(
                entries, passwords, maxConcurrent,
                [this, manager, entries, passwords, fast](
                    size_t index, const bot::ProxyCheckOutcome& outcome) {
                    if(fast)finishQuickProbe(*manager,entries[index],outcome,passwords[index]);
                    else finishGtProbe(*manager, entries[index], outcome, passwords[index]);
                }, fast));
        });
    if (!scheduled.isOk()) {
        for (const bot::ProxyEntry& entry : entries) {
            setProbe(keyOf(entry), false, true, false,
                     "could not schedule the test: " + scheduled.error().toString());
        }
        return;
    }
    notify("Testing " + countLabel(static_cast<uint64_t>(entries.size()), "proxy"),
           StatusKind::Success);
}

void ProxyPanel::removeMatching(core::AppContext& app, bool shadowbanned) {
    bot::ProxyPool& pool = app.bots->proxyPool();
    const auto matches = [&](const ProxyEntry& entry) {
        if (entry.lastCheckUnix == 0) {
            return false; // ponytail: unprobed is unknown, not dead
        }
        if (shadowbanned) {
            // The GT column alone decides: not green there means Growtopia
            // does not reach this exit, whatever HTTP/UDP said. (The old rule
            // also required httpOk, which silently kept the shadowbanned
            // rows that fail HTTP too -- the exact proxies this button
            // exists to clear.)
            return entry.probed && !entry.quickChecked && !entry.gtReachableNow;
        }
        return entry.isDown() || (!entry.tcpOk && entry.probed);
    };
    std::vector<ProxyEntry> doomed;
    for (const ProxyEntry& entry : pool.entries()) {
        if (matches(entry)) {
            doomed.push_back(entry);
        }
    }
    for (const ProxyEntry& entry : doomed) {
        app.bots->removeProxy(entry.host, entry.port, entry.user);
        passwords_.erase(entry.credentialKey);
    }
    if (!doomed.empty()) {
        static_cast<void>(app.bots->saveProxyPool());
        static_cast<void>(app.saveAll());
    }
    const std::string word = shadowbanned ? "shadowbanned" : "dead";
    if (doomed.empty()) {
        notify("No " + word + " proxies found");
    } else {
        notify("Removed " + std::to_string(doomed.size()) + " " + word + " proxies",
               StatusKind::Success);
    }
}

} // namespace zephyr::ui
