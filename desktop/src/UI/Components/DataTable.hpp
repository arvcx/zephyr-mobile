#pragma once

// The one table every data list in the app uses (PRD G-4).
//
// The rules it enforces, so no panel has to remember them:
//
//   * useful defaults. WidthFixed columns keep their declared starting size and
//     one column stretches into the remainder. Users may resize and reorder
//     columns; cells are submitted by stable column index.
//   * no horizontal scrolling. A table wider than its page is a layout bug, not
//     something to scroll past (NoScrollX). G-11 is about scrollbars: only the
//     body scrolls, and only vertically.
//   * sorting by clicking the header (G-5) is always available. The component
//     owns *which* column is sorted and in which direction; the panel owns the
//     comparator, because only it knows what a BotSnapshot's "Name" means.
//   * long cell text is ellipsised with the full value in a tooltip (G-6).
//     Every text cell goes through textCell(), which is the only way to draw
//     one, so a long world name cannot silently push a column's neighbours.
//
// What it deliberately does not do is own the data. A table that took a vector
// and a comparator would need a virtual call per cell or a type-erased row, and
// the alternative — the panel sorting its own vector and iterating — is both
// faster and the only way to get a stable comparator.

#include <string>
#include <vector>

#include <imgui.h>

#include "UI/UIWidgets.hpp"

namespace zephyr::ui {

/// One column. `width` is only read when `stretch` is false.
struct TableColumn {
    const char* label = "";
    float width = 80.0f;
    /// True for the single column that absorbs the leftover width. At most one
    /// column may stretch: two would split the space and leave the fixed columns
    /// with less than they asked for, which is the layout drift G-4 is about.
    bool stretch = false;
    /// Sorting is offered by default. A column that has no meaningful order
    /// (the actions column) turns it off rather than sorting on an empty value.
    bool sortable = true;
    /// Right-aligns the cell contents.
    bool rightAlign = false;
    /// Hides the header label but keeps the column (the actions column).
    bool hiddenLabel = false;
    /// Optional tooltip shown when the header cell is hovered. Used where the
    /// label alone would not say what the column means (a dot column).
    const char* tooltip = "";
};

/// Sort state, persisted per table id so the order survives a frame where the
/// user clicked something else.
struct TableSort {
    int column = -1;        ///< index into the column list, -1 for unsorted
    bool ascending = true;
};

class DataTable {
public:
    enum class ColumnLayout { Adjustable, Fixed };
    /// Fixed locks the declared widths and order while keeping sortable headers.
    /// Horizontal scrolling and hidden columns stay disabled.
    DataTable(const char* id, std::vector<TableColumn> columns, ImGuiTableFlags flags = 0,
              ColumnLayout layout = ColumnLayout::Adjustable, bool center = false);

    /// Begins the table and draws the header row, applying the sort state from
    /// the previous frame. Returns false when the table is clipped away, in
    /// which case the caller must still call end().
    bool begin(ImVec2 size = ImVec2(0.0f, 0.0f));
    void end();

    // -- rows ---------------------------------------------------------------
    /// Starts a row. Returns false when it is scrolled out of view, which lets
    /// a caller skip the cells for a row nobody can see.
    [[nodiscard]] bool nextRow();
    /// Moves to a column and returns the space available inside it, minus the
    /// cell padding, for cell() to use as its budget.
    [[nodiscard]] float nextColumn(int index);

    // -- cells --------------------------------------------------------------
    /// The one way to put text in a cell: ellipsised to the column, coloured,
    /// with the full text on hover (G-6).
    void textCell(int column, std::string_view text, StatusKind kind = StatusKind::Neutral);
    /// textCell() for a value that is genuinely absent. "-" is dimmed rather
    /// than drawn at full strength, because an empty field and a zero are not
    /// the same answer and the dimming is what says so.
    void emptyCell(int column, std::string_view placeholder = "-");
    /// A right-aligned number.
    void numberCell(int column, const std::string& value);

    // -- sorting ------------------------------------------------------------
    /// Column the table is sorted by, or -1. Read this *before* begin() on the
    /// next frame, sort the rows, then draw: the click that changes the order
    /// cannot re-sort the vector being iterated.
    [[nodiscard]] int sortedColumn() const { return sort_.column; }
    [[nodiscard]] bool ascending() const { return sort_.ascending; }
    /// Clears the sort. For a table whose contents change wholesale.
    void clearSort() { sort_ = TableSort{}; }

    /// The bits a caller's flags are stripped of, so a panel cannot ship a table
    /// with hidden columns or another horizontal scrolling surface.
    /// Exposed for tests and for a caller laying out around the table.
    [[nodiscard]] static int forbiddenFlags() noexcept;

private:
    /// Applies a header click to the sort state. Called from begin().
    void applyHeaderClicks(ImDrawList* draw);

    std::string id_;
    std::vector<TableColumn> columns_;
    ImGuiTableFlags flags_ = 0;
    bool center_ = false;
    /// Carried across frames, so the order is known before begin() runs.
    TableSort sort_;
    TableSort pending_;
    /// Set when begin() ran, so end() can assert the pairing in debug builds.
    bool begun_ = false;
    /// True only when ImGui::BeginTable() actually pushed a table. end() calls
    /// ImGui::EndTable() if and only if this is true — see the note in begin().
    bool tableOpen_ = false;
};

} // namespace zephyr::ui
