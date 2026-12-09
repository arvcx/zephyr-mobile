#pragma once

// Shared state handed to every panel.
//
// Kept in its own header so panels can include it without pulling in the whole
// UI manager (which would create an include cycle).

#include <cstdint>
#include <string>
#include <vector>

#include "UI/Render/AtlasTextures.hpp"
#include "UI/Components/WorldCanvas.hpp"

namespace zephyr::core {
struct AppContext;
class Application;
} // namespace zephyr::core

namespace zephyr::commands {
class CommandRegistry;
} // namespace zephyr::commands

namespace zephyr::ui {

/// Everything a panel is allowed to touch.
struct PanelContext {
    core::AppContext* app = nullptr;
    core::Application* application = nullptr;
    commands::CommandRegistry* commands = nullptr;

    uint32_t selectedBotId = 0;
    uint32_t focusBotId = 0;
    std::string selectedScript;

    WorldCanvasState worldCanvas{};
    /// Synced from appearance.performance_mode before every frame. The canvas
    /// reads this rather than a panel-local copy so every world view agrees.
    bool performanceMode = false;
    bool hideJammerBotNames = false;

    /// Set when a panel wants the tab bar to move, e.g. the World button on the
    /// Bots page. UIManager clears it after switching. Going through the context
    /// is what keeps a panel from needing a UIManager reference it cannot have.
    bool requestWorldPage = false;
    /// Set when a panel wants the nav to move to a specific page, stored as the
    /// Page enum value. -1 means "stay". This is how the Executor page's
    /// "Console" button reaches the Console page now that they are separate.
    int requestPage = -1;
    /// Set when a panel wants the Console page opened filtered to one bot (PRD
    /// C-4). 0 means "no request". Cleared by UIManager, which also performs the
    /// navigation — a panel cannot move the nav itself.
    uint32_t openConsoleForBot = 0;
    /// The bot's name, captured at click time because the bot may be gone by the
    /// time the Console draws, and a filter with no label reads as "all bots".
    std::string consoleBotName;
    /// Set when a panel wants a bot's *own* Logs tab opened — the Bots table's
    /// row action. 0 means "no request". Cleared by UIManager, which selects
    /// the bot, moves to the Bot detail section and tells the panel which
    /// sub-tab to show; a panel cannot do any of that itself.
    uint32_t openBotLogsFor = 0;
    /// The sub-tab to show: 0 All, 1 World, 2 Traffic.
    int openBotLogsTab = 1;
    /// Set when a panel changed assets.game_asset_root and wants the probe and
    /// the sprite cache rebuilt. UIManager owns the GL texture cache, so the
    /// panel cannot do this itself; asking is the same bargain as requestPage.
    bool requestAssetReload = false;

    /// Files dropped on the window this frame (UTF-8 paths). The UI manager
    /// only fills this on the pages that accept imports (Proxy and Switch) and
    /// clears it after the page has drawn; a panel that consumes one reads it
    /// during draw and does not have to clear the list itself.
    std::vector<std::string> droppedFiles;

    /// Sprite texture cache shared by every world view. Owned by the UI manager
    /// because the OpenGL context it uploads into belongs to the same place.
    AtlasTextures* atlas = nullptr;

    /// Which sub-panel a page is currently showing. A page hosts more than one
    /// panel when the eight top level tabs cannot each own a single feature.
    /// The executor page no longer hosts a second one: Console is its own page.
    int botsSection = 0;
    int databaseSection = 0;

    /// Runs a console command; output is routed to the console panel.
    void runCommand(const std::string& line);
};

} // namespace zephyr::ui
