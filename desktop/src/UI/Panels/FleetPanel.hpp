#pragma once

// Fleet list: every bot in one table, with the bulk actions and the row menu a
// botter expects.
//
// This is the "List" page, not the Bots page. The Bots page is where a bot is
// created and configured; this one is for scanning a fleet and acting on rows
// fast. The reference is the owner's Lucifer screenshot: a row of remove
// buttons, a table with ID / Name / Level / Ping / Status / Proxy / World /
// Position, a right-click menu (Connect, Remove, Remove Proxy) and a statistics
// strip along the bottom.
//
// Two columns the reference has and this build cannot fill:
//
//   Level  - not in any packet Zephyr decodes (AGENTS.md §8 records the same
//            gap for the Overview page).
//   Gems   - the balance is on the wire, but Zephyr only keeps the count it
//            last saw, not a per-item value; it is shown only when the bot has
//            reported one.
//
// They are drawn as "-" rather than dropped, because a column that appears and
// disappears with the data would reflow the table every time a bot connects.
// A dash says "not known", which is the truth; a missing column says nothing.

#include <cstdint>
#include <string>
#include <vector>

#include "UI/PanelContext.hpp"

namespace zephyr::ui {

class FleetPanel {
public:
    void draw(PanelContext& context);

private:
    /// The bot whose context menu is open, or 0. Persisted across frames because
    /// the popup lives until the user picks something or clicks away.
    uint32_t menuBotId_ = 0;
    /// A bot id awaiting a confirmation for Remove, or 0. Same two-press rule as
    /// the Bots page: removing a bot also drops its stored credential.
    uint32_t armedRemove_ = 0;
    std::vector<uint32_t> pendingRemoval_;
    bool confirmRemoval_ = false;

    std::string filter_;
    bool onlyOnline_ = false;
    /// Set once the panel has read its settings from the configuration file.
    bool settingsSeeded_ = false;

    /// Draws the right-click menu for `snapshot` when the row was right-clicked.
    void drawRowMenu(PanelContext& context, uint32_t botId);
};

} // namespace zephyr::ui
