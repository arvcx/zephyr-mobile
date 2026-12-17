#pragma once

// Application chrome: the single fixed window, the top navigation bar, the
// per-page sub-toolbar and the bottom action bar.
//
// Panels never open a window of their own any more. They call beginPanelPage()
// once and fill the space the page hands them, which is what keeps the layout
// looking like one tool instead of a stack of floating panels.

#include <cstddef>
#include <cstdint>
#include <string>

#include <imgui.h>

#include "UI/UIWidgets.hpp"

namespace zephyr::ui {

/// Keep the numeric values aligned with kPages. New pages go at the end.
enum class Page : uint8_t {
    Bots = 0,
    List,
    Executor,
    Console,
    World,
    Proxy,
    Database,
    Settings,
    Count,
};

struct PageDescriptor {
    Page page;
    const char* label;
    const char* glyph;
    const char* shortcut;
    /// One-line page purpose, drawn beside the shortcut on a wide window.
    const char* subtitle = "";
};

const PageDescriptor& pageDescriptor(Page page);
Page pageFromIndex(int index);

/// How many pages there are. Derived from the enum so adding one cannot leave a
/// hard coded count behind in a log line.
constexpr int pageCount() {
    return static_cast<int>(Page::Count);
}

/// Opens the full-viewport host window. Always pair with endHost().
bool beginHost();
void endHost();

constexpr bool isToolsPage(Page page) {
    return page == Page::World || page == Page::Console;
}

/// Draws the main tabs and returns the selected page.
Page drawTopNavigation(Page current, Page lastTool = Page::World);
bool navigationTab(const char* label, const ImVec2& size, bool active);

/// The page header: the page's name and its one-line purpose, on one baseline.
///
/// Every page gets one, drawn by the UI manager above the page's own content,
/// so the reader always knows which page they are on and what it is for. The
/// purpose comes from `PageDescriptor::subtitle`.
void pageHeader(Page page);

/// Opens the page area below navigation. Pair with endContentRegion().
bool beginContentRegion(bool fullWidth = false);
void endContentRegion();

/// A page-level toolbar row. Pair with
/// endToolbarRow.
bool beginToolbarRow(const char* id);
void endToolbarRow();

/// A page-level action bar pinned to the bottom. Pair with endActionBarRow.
bool beginActionBar(const char* id);
void endActionBarRow();

/// The visual weight of an action. One Primary per view: the action the page
/// exists for. Destructive always goes through confirmAction() as well.
enum class ButtonVariant : uint8_t { Primary, Secondary, Destructive, Quiet };

/// Action button with an icon and a label. Returns true on click.
///
/// The width defaults to fitting the content, which is what a toolbar of a
/// different button count needs. Pass `buttonCount` to get equal columns
/// instead; the row is split into that many parts, so a caller that wants the
/// old fixed grid just passes the number of buttons it has.
///
/// `width` wins over both when a caller lays out its own row: `buttonCount`
/// divides the width that is *left* at each call, which shrinks after every
/// SameLine(), so a row that needs every button the same size computes it once
/// and passes it here.
bool actionButton(const char* glyph, const char* label, bool enabled = true,
                  const char* tooltip = nullptr, int buttonCount = 0, float width = 0.0f,
                  ButtonVariant variant = ButtonVariant::Secondary);

/// Opens the content region of the current page. Pair with endPanelPage().
///
/// The flags form exists for the few pages that lay their whole content out to
/// fit (the Bots tab): a scrolling page child of height 0 grows to its content
/// and pushes a scrollbar onto the tab, so such a page opens a fixed-size,
/// non-scrolling child instead and lets only its table scroll.
bool beginPanelPage(const char* id);
bool beginPanelPage(const char* id, const ImVec2& size);
bool beginPanelPage(const char* id, const ImVec2& size, ImGuiWindowFlags flags);
void endPanelPage();

/// Height of the bottom action bar, so a page can reserve the space.
float actionBarHeight();

/// Segmented selector for pages that host more than one existing panel. The
/// underline slides between the labels. Returns the index of the button
/// pressed this frame, or -1.
int sectionTabs(const char* id, int current, const char* const labels[], int count,
                bool fillWidth = false);

// ---------------------------------------------------------------------------
// Settings form helpers
//
// A two column layout: a fixed label column on the left, the widget filling the
// rest. Every one of these draws exactly one row, so a settings page is a flat
// list of calls with no manual SameLine bookkeeping.
// ---------------------------------------------------------------------------

/// Fraction of the row width taken by the label column.
constexpr float kLabelColumnFraction = 0.30f;

/// Section title with a rule underneath; separates groups in a settings page.
void formSection(const char* title);
/// Read-only value row, tinted by status.
void formValue(const char* label, const std::string& value,
               StatusKind kind = StatusKind::Neutral);

} // namespace zephyr::ui
