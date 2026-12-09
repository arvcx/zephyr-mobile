#pragma once

// Switch page: pick which bot the rest of the UI is looking at, and drive that
// bot's connection state.
//
// Everything here goes through BotManager or the command registry, so the page
// owns no state of its own beyond the last status line it printed and the
// Proxied/Direct filter the user last picked.

#include <cstdint>

#include "UI/PanelContext.hpp"

namespace zephyr::ui {

class DataTable;
struct BotSnapshot;

class SwitchPanel {
public:
    void draw(PanelContext& context);

    /// Imports accounts from a .txt body (dropped on the page or chosen through
    /// the file picker): `name|ltoken`, `user|password`, or a bare ltoken. A bot
    /// created this way is not started; it only joins the fleet.
    void importAccounts(PanelContext& context, const std::string& text);

private:
    /// Handles the .txt files the UI manager routed to this page this frame.
    void importDroppedFiles(PanelContext& context);
    /// The elevated-Release fallback for a drop (Windows blocks Explorer drops
    /// across integrity levels), and a discoverable alternative in Debug.
    void importFileDialog(PanelContext& context);

    /// Which proxy-link states the table shows. A cheap filter, per the brief:
    /// it narrows the rows already in memory and adds no query of its own.
    enum class ProxyFilter : int {
        All = 0,
        Proxied,
        Direct,
    };

    std::string status_;
    int proxyFilter_ = 0;
};

} // namespace zephyr::ui
