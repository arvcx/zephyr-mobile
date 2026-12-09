#include "UI/Components/DataTable.hpp"

#include <algorithm>
#include <cassert>
#include <map>
#include <utility>

#include <imgui.h>

#include "UI/UIIcons.hpp"
#include "UI/UITheme.hpp"

namespace zephyr::ui {

namespace {

ImVec4 rgba(const ImVec4& color, float alpha = 1.0f) {
    return ImVec4(color.x, color.y, color.z, alpha);
}

/// Storage for the sort state, keyed by table id.
///
/// This is deliberately a function-local static rather than a member: a table's
/// sort belongs to the table's *identity*, and two panels can be showing the
/// same table id at different times. A member would reset the order every time
/// the panel was reconstructed, and the user's sort would silently disappear on
/// a page switch.
TableSort& sortFor(const char* id) {
    static std::map<std::string, TableSort> states;
    return states[id != nullptr ? id : ""];
}

} // namespace

int DataTable::forbiddenFlags() noexcept {
    return ImGuiTableFlags_ScrollX | ImGuiTableFlags_Hideable;
}

DataTable::DataTable(const char* id, std::vector<TableColumn> columns, ImGuiTableFlags flags,
                     ColumnLayout layout, bool center)
    : id_(id != nullptr ? id : "##table"), columns_(std::move(columns)), center_(center) {
    assert(!columns_.empty() && "a table with no columns cannot be laid out");

    // Enforce the single-stretch rule before any of it reaches ImGui, because
    // two stretch columns would quietly take the space the fixed ones asked for
    // and the layout would drift with the window width.
    int stretchCount = 0;
    for (size_t i = 0; i < columns_.size(); ++i) {
        if (columns_[i].stretch) {
            ++stretchCount;
        }
    }
    if (stretchCount > 1) {
        bool seen = false;
        for (TableColumn& column : columns_) {
            if (column.stretch) {
                column.stretch = !seen;
                seen = true;
            }
        }
    }
    if (stretchCount == 0 && !columns_.empty()) {
        // A table where nothing stretches is a table with a gap on the right.
        // The last column is the least bad place for the leftover width.
        columns_.back().stretch = true;
    }

    // Tables are resizable and reorderable, but never horizontally scrollable
    // or hideable. Stable column indices keep row data attached to the logical
    // column even when the user changes its visual position.
    //
    // A panel can still compose extra table behaviour through `flags`; the
    // forbidden flags are stripped here so the shared layout stays contained.
    // NoSavedSettings prevents stale widths/order from an older responsive
    // column set from being restored on a later launch.
    flags_ = (flags & ~forbiddenFlags()) | ImGuiTableFlags_SizingStretchProp |
             ImGuiTableFlags_NoSavedSettings;
    if (layout == ColumnLayout::Adjustable) {
        flags_ |= ImGuiTableFlags_Resizable | ImGuiTableFlags_Reorderable;
    }
    // The body scrolls, and only the body. ScrollY is not forced on, so
    // a caller embedding a table inside its own scrolling child wants a table
    // that grows with its rows — but ScrollX is, because a data table is never
    // wider than its page by design.
    sort_ = sortFor(id_.c_str());
    pending_ = sort_;
}

bool DataTable::begin(ImVec2 size) {
    assert(!begun_ && "DataTable::begin called twice without end");
    begun_ = true;

    // **EndTable() is only valid if BeginTable() returned true.** This is the
    // opposite of the rule people carry over from ImGui's Begin/End pairs, and
    // it is specific to tables in this version: BeginTableEx has two early-outs
    // that return false *without* pushing a table onto the stack —
    //
    //   * imgui_tables.cpp, `if (outer_window->SkipItems) return false;`
    //   * the clipped case, `IsClippedEx(outer_rect)`, reachable only when the
    //     table uses ScrollX or ScrollY.
    //
    // Calling EndTable() after one of those pops a table that was never pushed,
    // which trips "EndTable() call should only be done while in BeginTable()
    // scope". Because the clipped path depends on where the table lands in the
    // window, that makes it intermittent: it fires on some frames and not others.
    tableOpen_ = ImGui::BeginTable(id_.c_str(), static_cast<int>(columns_.size()), flags_, size);
    if (!tableOpen_) return false;
    ImGui::TableSetupScrollFreeze(0, 1);

    for (size_t i = 0; i < columns_.size(); ++i) {
        const TableColumn& column = columns_[i];
        ImGuiTableColumnFlags columnFlags =
        column.stretch ? ImGuiTableColumnFlags_WidthStretch
                        : ImGuiTableColumnFlags_WidthFixed;
        // A hidden column still needs a unique ID: two hidden columns sharing
        // "##col" collide, and ImGui then reconciles them as if a column moved.
        const std::string hidden = "##col" + std::to_string(i);
        ImGui::TableSetupColumn(column.hiddenLabel ? hidden.c_str() : column.label, columnFlags,
                                column.width);
    }
    ImDrawList* draw = ImGui::GetWindowDrawList();
    applyHeaderClicks(draw);
    // The sort the caller should use was published before begin() ran, so commit
    // the pending state now: the click that changed it happened while drawing
    // the header, and this frame's rows were already sorted by the old one.
    sort_ = pending_;
    return true;
}

void DataTable::applyHeaderClicks(ImDrawList* draw) {
    // The header is drawn by hand rather than by TableHeadersRow, because
    // ImGui's own header row gives no way to tell *which* column was clicked —
    // there is no per-column hit test exposed. One invisible button per column
    // gives an exact answer and lets the sort arrow be drawn in the same place
    // the label is, which is where a user looks for it.
    const ImGuiStyle& style = ImGui::GetStyle();
    const Palette p = palette();
    const float labelHeight = ImGui::GetTextLineHeight();
    const float sortWidth = ImGui::CalcTextSize(icon::CaretDown).x + 4.0f;

    ImGui::TableNextRow(ImGuiTableRowFlags_Headers, labelHeight + style.CellPadding.y * 2.0f);

    // One pass over stable column indices. A visual reorder must never move a
    // row value under a different header.
    //
    // This was two loops: the first walked every column, the second walked the
    // non-sortable ones *again* to give them a height. That put the cursor past
    // the last column and then called TableNextColumn() on it, which is an
    // out-of-range access — an assertion in a debug build and silent memory
    // corruption in Release, because IM_ASSERT compiles out. It fired on the
    // Bots page, which is the page the app opens on.
    for (size_t i = 0; i < columns_.size(); ++i) {
        const TableColumn& column = columns_[i];
        ImGui::TableSetColumnIndex(static_cast<int>(i));
        if (!column.sortable || column.hiddenLabel) {
            // A non-sortable header is still a header. The old branch only
            // emitted a dummy item, leaving Password/SOCKS5/HTTP/UDP/GT as
            // anonymous columns on the Proxy page.
            ImGui::Dummy(ImVec2(std::max(1.0f, ImGui::GetContentRegionAvail().x), labelHeight));
            const bool hovered = ImGui::IsItemHovered();
            const ImVec2 min = ImGui::GetItemRectMin();
            const ImVec2 max = ImGui::GetItemRectMax();
            std::string label;
            if (!column.hiddenLabel) {
                float textX = min.x;
                label = ellipsize(column.label, max.x - textX);
                if (center_) textX += (max.x - textX - ImGui::CalcTextSize(label.c_str()).x) * 0.5f;
                draw->AddText(ImGui::GetFont(), ImGui::GetFontSize(),
                              ImVec2(textX, min.y),
                              ImGui::ColorConvertFloat4ToU32(
                                  rgba(hovered ? p.textPrimary : p.textSecondary)),
                              label.c_str());
            }
            if (hovered && column.tooltip[0] != '\0') {
                setTooltip(column.tooltip);
            } else if (hovered && !column.hiddenLabel && label != column.label) {
                setTooltip(column.label);
            }
            continue;
        }
        ImGui::PushID(static_cast<int>(i));
        const bool clicked = ImGui::InvisibleButton("##header", ImVec2(std::max(1.0f, ImGui::GetContentRegionAvail().x),
                                                  labelHeight),
                               ImGuiButtonFlags_EnableNav);
        const bool hovered = ImGui::IsItemHovered();
        const bool focused = ImGui::IsItemFocused();
        const bool active = sort_.column == static_cast<int>(i);
        const ImVec2 min = ImGui::GetItemRectMin();
        const ImVec2 max = ImGui::GetItemRectMax();
        // Arrow first so the label's x does not shift when the column becomes
        // sorted: a label that jumps sideways on click is unreadable on a table
        // with a lot of rows.
        const float arrowWidth = active ? sortWidth : 0.0f;
        const std::string label = ellipsize(column.label, max.x - min.x - arrowWidth);
        float textX = min.x;
        if (center_) textX += (max.x - min.x - arrowWidth - ImGui::CalcTextSize(label.c_str()).x) * 0.5f;
        if (active) {
            const bool ascending = pending_.ascending;
            draw->AddText(ImGui::GetFont(), ImGui::GetFontSize(),
                          ImVec2(textX, min.y),
                          ImGui::ColorConvertFloat4ToU32(rgba(p.accent)),
                          ascending ? icon::CaretUp : icon::CaretDown);
            textX += sortWidth;
        }
        draw->AddText(ImGui::GetFont(), ImGui::GetFontSize(), ImVec2(textX, min.y),
                      ImGui::ColorConvertFloat4ToU32(
                          rgba(active || hovered || focused ? p.textPrimary : p.textSecondary)),
                      label.c_str());
        if (hovered) {
            // A header that had to be ellipsised still has to say what it is.
            // The column's own explanation wins when it has one; otherwise the
            // full label, then the generic "click to sort" note.
            if (column.tooltip[0] != '\0') {
                setTooltip(column.tooltip);
            } else if (label != column.label) {
                setTooltip(std::string(column.label) + " — click to sort");
            } else {
                setTooltip(active ? (pending_.ascending ? "Sorted ascending. Click to reverse."
                                                         : "Sorted descending. Click to reverse.")
                                  : "Click to sort by this column");
            }
        }
        if (clicked) {
            // Clicking the sorted column reverses it; clicking another starts
            // ascending. The convention every table the user already knows uses.
            if (pending_.column == static_cast<int>(i)) {
                pending_.ascending = !pending_.ascending;
            } else {
                pending_.column = static_cast<int>(i);
                pending_.ascending = true;
            }
        }
        ImGui::PopID();
    }
}

void DataTable::end() {
    assert(begun_ && "DataTable::end called without begin");
    begun_ = false;
    // Only when BeginTable() actually began a table. See the note in begin().
    if (tableOpen_) {
        tableOpen_ = false;
        ImGui::EndTable();
    }
    sortFor(id_.c_str()) = sort_;
}

bool DataTable::nextRow() {
    // A row cannot be started on a table that BeginTable already clipped away.
    // ImGui ignores it rather than reporting it, which is how a caller ends up
    // with cells drawn into no column at all — so this refuses loudly instead.
    assert(begun_ && "DataTable::nextRow called without begin");
    if (!begun_) {
        return false;
    }
    ImGui::TableNextRow();
    // true means the row is scrolled into view. Returning it lets a caller skip
    // the expensive cells for rows nobody can see, which is what C-10 asks of
    // the log list and what every long table here should be doing.
    return ImGui::IsItemVisible();
}

float DataTable::nextColumn(int index) {
    assert(begun_ && "DataTable::nextColumn called without begin");
    assert(index >= 0 && index < static_cast<int>(columns_.size()));
    if (!begun_ || index < 0 || index >= static_cast<int>(columns_.size())) {
        return 0.0f;
    }
    ImGui::TableSetColumnIndex(index);
    if (center_) return std::max(0.0f, ImGui::GetContentRegionAvail().x);
    const TableColumn& column = columns_[static_cast<size_t>(index)];
    // Measure the table column itself, not GetContentRegionAvail(). Inside a
    // table that value can describe the remaining host region after ImGui has
    // moved the cursor through draw channels; on the Bots table a 170px Name
    // column consequently reported about 40px and "demo_bot" rendered as
    // "dem". The table API is the authority for the resolved width after all
    // fixed/stretch sizing and DPI padding have been applied.
    const ImGuiStyle& style = ImGui::GetStyle();
    const float padding = column.rightAlign
                              ? style.CellPadding.x
                              : style.CellPadding.x * 2.0f;
    return std::max(0.0f, ImGui::GetColumnWidth(index) - padding);
}

void DataTable::textCell(int column, std::string_view text, StatusKind kind) {
    const float available = nextColumn(column);
    if (center_) {
        const std::string shown = ellipsize(text, available);
        ImGui::SetCursorPosX(ImGui::GetCursorPosX() +
                           std::max(0.0f, (available - ImGui::CalcTextSize(shown.c_str()).x) * 0.5f));
    }
    textEllipsized(text, available, kind);
}

void DataTable::emptyCell(int column, std::string_view placeholder) {
    textCell(column, placeholder, StatusKind::Idle);
}

void DataTable::numberCell(int column, const std::string& value) {
    textCell(column, value);
}

} // namespace zephyr::ui
