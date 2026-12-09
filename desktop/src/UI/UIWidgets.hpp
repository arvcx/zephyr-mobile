#pragma once

// Shared widgets used by every panel.
//
// Keeping them here is what makes the panels look like one product instead of a
// dozen ImGui demos.

#include <cstdint>
#include <functional>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

#include <imgui.h>

namespace zephyr::bot {
class Bot;
}

namespace zephyr::ui {

void worldSelectMenu(bot::Bot& bot, std::string& worldName, std::string& status);

enum class StatusKind : uint8_t {
    Neutral = 0,
    Running,
    Success,
    Warning,
    Error,
    Idle,
};

/// Unix expiry seconds as a local YYYY-MM-DD date; "never" for a perpetual license.
[[nodiscard]] std::string licenseExpiryText(int64_t epochSeconds);

/// Coloured dot plus optional label. Returns true on click.

/// Small coloured dot only.
void statusDotSmall(StatusKind kind, const std::string& tooltip = {});

/// Dashboard stat tile: label, value, optional hint.

/// Section title with a thin rule underneath.
void sectionHeader(const std::string& title, const std::string& hint = {});

/// One heading component for the whole app. Page titles are large, card titles
/// are one step above body text, and inline group labels are captions; the rule
/// under the title is kept for page sections only, because a rule inside a card
/// already has a border.
enum class SectionLevel : uint8_t { Page, Card, Inline };
void sectionLabel(const std::string& title, const std::string& hint = {},
                 SectionLevel level = SectionLevel::Page);

/// Key/value row used in detail panels.

/// Left aligned label + right aligned value, like a properties table.
void propertyRow(const std::string& key, const std::string& value);
/// Same, with the value tinted by a status (a refusal, a count that matters).
void propertyRow(const std::string& key, const std::string& value, StatusKind kind);

/// A destructive-action confirmation modal. `open` is a *request* flag: set it
/// to true and call this every frame; the flag is cleared when the popup opens.
/// Returns true once, on the frame the confirm button is pressed. The caller
/// performs the destructive action and never relies on a toast for it.
bool confirmAction(const char* id, bool& open, const std::string& title,
                   const std::string& body, const std::string& confirmLabel = "Delete");

/// Badge / chip.
void badge(const std::string& text, StatusKind kind = StatusKind::Neutral);

/// Search input with a clear button. Returns true when the query changed.
bool searchInput(const std::string& id, std::string& query, const std::string& placeholder = "Search");

/// Single line text input bound to a std::string. Returns true when edited.
///
/// **Never call ImGui::InputText with a std::string's data() and capacity().**
/// ImGui writes into the buffer it is given and never updates the string's
/// size, so the text appears in the widget while `value.empty()` stays true and
/// whatever gates on the string — a disabled button, a validation check — sees
/// nothing was typed. Every panel that did that had a dead field, and it failed
/// silently: no error, no assertion, just a form that ignored you. This copies
/// in and out through a real buffer instead.
bool textField(const std::string& id, std::string& value,
               const std::string& placeholder = {},
               ImGuiInputTextFlags flags = 0,
               float width = -1.0f);

/// As textField, for a password: the same sync, rendered masked.
bool passwordField(const std::string& id, std::string& value,
                   const std::string& placeholder = "Password", float width = -1.0f);

/// Multi line text input bound to a std::string. Same sync, same reason.
bool textArea(const std::string& id, std::string& value, const ImVec2& size,
              ImGuiInputTextFlags flags = 0);

/// Text with a status colour.
///
/// `wrap` is for a sentence a user has to read in full: a one-line status can
/// hang its text on a tooltip, but a refusal that explains what to do next must
/// not be cut at the panel edge.
void coloredText(const std::string& text, StatusKind kind, bool wrap = false);

/// Shortens `text` so it fits in `maxWidth`, ending in an ellipsis when it had
/// to cut (PRD G-6). Never returns more than `maxWidth` wide, and never returns
/// an empty string for non-empty input.
///
/// ImGui clips overflowing text at the widget edge with a hard cut, which loses
/// the part a user actually needs to tell two rows apart. Ellipsising instead
/// keeps the beginning, which is the part that identifies a name.
///
/// Measures with the current font, so callers must be inside a frame. `font` is
/// optional for callers that are drawing into a draw list rather than a widget.
std::string ellipsize(std::string_view text, float maxWidth, ImFont* font = nullptr);

/// Text drawn through ellipsize(), with the full text in a tooltip when it did
/// not fit. This is the default way to put a possibly-long value into a cell, a
/// list row or a label column.
void textEllipsized(std::string_view text, float maxWidth, StatusKind kind = StatusKind::Neutral);

/// TextEllipsized() across the space a widget actually has. Use inside an
/// InputText/Combo/Selectable whose content may be longer than the widget.
void textEllipsizedCurrent(std::string_view text, StatusKind kind = StatusKind::Neutral);

/// The colour coloredText() would use, for callers that draw their own text.
ImVec4 statusColor(StatusKind kind);

/// Muted helper text. `wrap` wraps against the current window's content edge,
/// which is what a sentence inside a half-width card needs: an unwrapped line
/// is clipped at the card's border mid-word.
void mutedText(const std::string& text, bool wrap = false);

/// Monospace block (packet hex, script output).

/// Monospace text, used by the console and the log views.

/// Draws text the way the game draws it: `` `x `` switches to one of
/// Growtopia's own colours, `` `` `` ends the colour, and the text wraps
/// at the content width. `base` is the colour of everything no code coloured,
/// so a warning line stays warning-coloured where the server said nothing about
/// a colour.
///
/// The wrapping is done here, not by ImGui::TextWrapped, because a colour can
/// change mid-line and ImGui has no rich text: a run drawn with AddText wraps
/// against its own start, which would indent every continuation line under it.
///
/// `maxWidth` > 0 draws **one line**, cut at that width with a trailing `...`
/// instead of wrapping — a column grid (the console) needs one row per record.
/// The return value says whether it had to cut, so a caller can put the full
/// text in a tooltip; it is always false when wrapping.
bool growtopiaText(const std::string& text, ImU32 base, float maxWidth = 0.0f);

/// A framed container with a title bar. endCard() must always be called, even
/// when beginCard() returned false — BeginChild always pushes a window.
///
/// The box is exactly as tall as its own contents, and `width` of 0 means "as
/// wide as the room there is". A card is a whole item, so `SameLine()` between
/// two of them is a row of cards and a half-width `width` is what makes a two
/// column grid. See the note on beginCard in UIWidgets.cpp.
bool beginCard(const std::string& id, const std::string& title = {}, float width = 0.0f,
               std::optional<float> height = std::nullopt);
void endCard();

/// A labelled on/off switch: the label on the left, the switch on the right,
/// and the whole row clickable. Returns true on the frame the value was flipped.
///
/// The state it edits is the caller's; this only draws it and reports the flip.
/// This is the only control the app uses for a single on/off setting (PRD §5.4);
/// a checkbox remains for a genuine multi-select list such as the World view
/// layers.
///
/// `width` of 0 fills the row, which is what a settings card wants. Pass
/// toggleSwitchWidth() for a compact switch in a toolbar, then SameLine() the
/// next control.
bool toggleSwitch(const std::string& id, const std::string& label, bool& value,
                  float width = 0.0f);

/// Width toggleSwitch() takes when it is placed inline: the label, the gap and
/// the track. Measuring it through this function keeps the toolbar call sites
/// from repeating the track's pixel width.
float toggleSwitchWidth(const std::string& label);

/// Slider for a millisecond delay. The readout is "N ms" below one second and
/// switches to seconds ("1.5 s", "3 s") from 1000 ms up — four-digit
/// millisecond numbers are hard to compare at a glance, and the number a user
/// reasons about is the seconds it really means.
///
/// The label is drawn in a left column so several sliders line up; `labelWidth`
/// is the widest label of the group (0 measures this one). The readout is
/// painted over the track the way ImGui paints its own format string, because
/// a format string cannot change its own unit mid-drag.
///
/// Returns true while the value is changing, exactly like ImGui::SliderInt, so
/// `IsItemDeactivatedAfterEdit()` after the call says when an edit ended.
///
/// A manual text input box sits beside the slider, so a delay can be typed in
/// instead of dragged. When `ended` is non-null it receives true on the frame an
/// edit (drag release or text input finish) actually ended, which is the moment
/// to persist.
bool delaySlider(const std::string& id, const std::string& label, int& value, int minMs, int maxMs,
                 float labelWidth = 0.0f, bool* ended = nullptr);

/// One square of a reachGrid().
struct GridCell {
    /// Filled with the accent: part of the selection's footprint.
    bool lit = false;
    /// Clickable. An inert square floats on the plain surface instead, which is
    /// what makes the unreachable part of a grid read as "nothing here" rather
    /// than as a control that does nothing when it is pressed.
    bool enabled = false;
    /// Draws the bot glyph in the middle of the square: where the bot stands.
    bool anchor = false;
    /// What a click on this square selects.
    int value = 0;
    /// Hover tooltip.
    std::string tooltip;
    const char* glyph = nullptr;
};

/// A clickable square grid: the place-and-break position picker (a 3x3 square
/// around the bot, one cell selected).
///
/// `cells` is row major and `columns` is the row width, so the caller describes
/// the geometry. The drawing, the hit test and the theme stay here so any grid
/// added later cannot drift away visually.
///
/// Returns true when a square was clicked, having written its `value` into
/// `selected`.
bool reachGrid(const std::string& id, const std::vector<GridCell>& cells, int columns,
               int& selected, float cellSize = 0.0f);

/// Tooltip helper: call inside the if-block.
void setTooltip(const std::string& text);

/// Spinner + label for empty states. `glyph` defaults to the info icon and is
/// drawn centred above the title; pass a different one when the reason is more
/// specific (a warning triangle, a question mark).
///
/// `actionLabel` plus `action` add a filled button under the hint: the one
/// thing that fills this state. An empty state that only reports the absence
/// sends the user hunting for the button that would have fixed it, and the
/// button is often on another part of the page.
void emptyState(const std::string& title, const std::string& hint = {},
                const char* glyph = nullptr, const char* actionLabel = nullptr,
                std::function<void()> action = nullptr);

/// A labelled integer field: the label on the left, a compact stepper on the
/// right (a value box between a minus and a plus).
///
/// The stock `ImGui::InputInt` is the wrong control here: its step buttons
/// only appear on hover, it puts the label *after* the value, and it looks
/// like a stray text field in a page of framed controls. This one reads as
/// part of the same form as the switch next to it.
///
/// Returns true when the value changed.
bool numberField(const std::string& id, const std::string& label, int& value,
                 int minValue, int maxValue, int step = 1);

/// Byte/second/number formatting helpers used across panels.
std::string formatBytes(uint64_t bytes);
std::string formatDuration(uint64_t milliseconds);
std::string formatCount(uint64_t value);

/// "1 tile" / "3 tiles": the count and its noun as a phrase. Panels used to
/// print "tile(s)", which reads as debug output in a sentence a user is meant
/// to read. `plural` is only needed where a trailing "s" is wrong ("entry" →
/// "entries", "ID" → "IDs"). The second overload takes an already formatted
/// number for counts that go through formatCount().
std::string countLabel(uint64_t count, const std::string& singular,
                       const std::string& plural = {});
std::string countLabel(const std::string& formatted, uint64_t count,
                       const std::string& singular, const std::string& plural = {});

/// Formats a millisecond value for a control's own readout: "750 ms", "1 s",
/// "1.5 s". Unlike formatDuration() it never switches to "1m 0s": a slider's
/// value stays in one unit until the value itself changes unit.
std::string formatDelay(uint64_t milliseconds);

/// Always all three fields: "0h 3m 12s". For a hover readout that answers
/// "how long has this been online", where a summarised unit ("3.2m") is not
/// what was asked for. formatDuration() stays the choice for a column that has
/// to stay narrow.
std::string formatClock(uint64_t milliseconds);

/// Opens the OS file picker filtered to .txt and returns the chosen path in
/// UTF-8; false when the user cancelled. Blocking — it runs its own modal
/// message loop, so call it from a click handler.
///
/// This is the fallback for a Release build: the app is elevated (PRD v0.2
/// ADM-1/ADM-2) and Windows blocks Explorer drag-and-drop onto an elevated
/// window (UIPI), so dropping a file only works in a Debug run.
bool pickTextFile(const std::string& title, std::string& outPath);

/// Picks an existing .lua file, or a destination with overwrite confirmation.
bool pickLuaFile(const std::string& title, std::string& outPath,
                 const std::string& suggestedName = {});
bool pickSettingsFile(const std::string& title, std::string& outPath,
                 const std::string& suggestedName = {});

/// Reads a .txt file chosen from the picker or dropped on the window. Refuses
/// anything that is not a .txt or is larger than 8 MB, strips a UTF-8 BOM, and
/// writes one sentence to `error` on failure.
bool readTextFile(const std::string& utf8Path, std::string& text, std::string& error);

} // namespace zephyr::ui
