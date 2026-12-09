#pragma once

// Console panel: global log with search, bot and source filters,
// auto-scroll, pause, clear and export.

#include "UI/PanelContext.hpp"
#include "Core/Logger.hpp"

#include <cstdint>
#include <memory>
#include <mutex>
#include <string>
#include <vector>

#include <imgui.h>

namespace zephyr::ui {

class ConsolePanel {
public:
    ConsolePanel();
    ~ConsolePanel();

    void draw(PanelContext& context);
    /// Returns true when the user asks to return the console to its page.
    bool drawFloating(PanelContext& context);
    [[nodiscard]] bool floating() const noexcept { return floating_; }
    void openFloating() noexcept { floating_ = focusFloating_ = true; }
    void focusFloating() noexcept { focusFloating_ = true; }
    void closeFloating() noexcept { floating_ = focusFloating_ = false; }

    /// Shows only one bot's records, and parks the view at the newest line
    /// (PRD C-2, C-4). This is what the Bots page's "Open console" action calls;
    /// it is public because the navigation happens in UIManager, not here.
    void focusBot(uint32_t botId, std::string name);

    /// Current bot filter, 0 for all. UIManager shows it in the page title so a
    /// filtered console is never mistaken for a quiet one.
    [[nodiscard]] uint32_t botFilter() const noexcept { return botFilter_; }

private:
    enum class Source { All, Script, Growtopia, Application };
    void drawContents(PanelContext& context);
    /// The log sink fires on whichever thread logged, so every access to the
    /// buffer is guarded and the frame works on a snapshot.
    void append(const core::LogRecord& record);

    /// Stable per-bot colour, derived from the id alone (PRD C-3).
    [[nodiscard]] static ImVec4 botColor(uint32_t botId);
    /// Removes one record by its append-time identity, from the live ring and
    /// the frozen (paused) copy both.
    void removeRecord(uint64_t seq);

    std::string filter_;
    Source source_ = Source::All;
    bool autoScroll_ = true;
    bool paused_ = false;
    bool floating_ = false;
    bool focusFloating_ = false;
    /// How many records the ring keeps. Read from the config once and applied on
    /// the next append, so the toolbar can change it without a restart.
    size_t maxRecords_ = 5000;
    /// Bumped under the ring lock by every mutation. The filtered index list is
    /// cached against it plus the filter tuple: re-running colorStripped over
    /// 5000 records every frame was the page's whole cost.
    uint64_t ringVersion_ = 0;
    uint64_t visibleVersion_ = static_cast<uint64_t>(-1);
    std::string visibleFilter_;
    Source visibleSource_ = Source::All;
    uint32_t visibleBot_ = 0;
    /// Which bot to show, 0 for every bot (PRD C-2). Set from the Bots page's
    /// "Open console" action as well as from the toolbar, so a user can arrive
    /// at a filtered console without touching this page first.
    uint32_t botFilter_ = 0;
    /// The name for botFilter_, captured when it is set, because BotManager may
    /// have no such bot by the time the Console draws (a deleted bot) and an
    /// empty combo would read as "all bots" while silently filtering to nothing.
    std::string botFilterName_;
    /// True while the view is parked at the bottom. Auto-scroll turns itself off
    /// when the user scrolls up (PRD C-6) and the "Jump to latest" button turns
    /// it back on, which is more discoverable than a checkbox the user has to
    /// notice has changed.
    bool atBottom_ = true;
    bool jumpPending_ = false;
    mutable std::mutex mutex_;
    std::vector<core::LogRecord> buffer_;
    std::vector<core::LogRecord> frozen_;   ///< shown while paused
    /// Scratch snapshot for one frame's draw/copy/export. A member, not a
    /// local: assignment reuses its capacity, so a steady frame allocates
    /// nothing. The cached index list refers to its size, hence ringVersion_.
    std::vector<core::LogRecord> snapshot_;
    /// Sequence numbers handed out by append() so a per-line Remove can delete
    /// the exact record by identity: indices into the buffer do not survive new
    /// records appended between the snapshot and the click on another thread.
    uint64_t nextSeq_ = 1;
    /// Indices into the snapshot that pass the filters. Rebuilt per frame and is
    /// the only per-frame allocation; ImGuiListClipper then draws only the rows on
    /// screen (PRD C-10).
    std::vector<size_t> visible_;
    bool settingsSeeded_ = false;
    struct SinkGuard {
        std::mutex mutex;
        bool alive = true;
    };
    std::shared_ptr<SinkGuard> sinkGuard_ = std::make_shared<SinkGuard>();
};

} // namespace zephyr::ui
