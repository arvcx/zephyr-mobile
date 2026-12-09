#include "UI/UIWidgets.hpp"

#include <algorithm>
#include <array>
#include <cctype>
#include <cfloat>
#include <cstdio>
#include <cstring>
#include <ctime>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <string>

#include <imgui.h>

#include "UI/UIIcons.hpp"
#include "Bot/Bot.hpp"

#if defined(_WIN32)
// windows.h defines min/max macros that collide with std::min/max and with the
// ImGui headers, and it must come after them; NOMINMAX and WIN32_LEAN_AND_MEAN
// keep it to what the file picker needs. shobjidl.h carries IFileOpenDialog and
// objbase.h the COM entry points (ole2.h is excluded by WIN32_LEAN_AND_MEAN).
#ifndef NOMINMAX
#define NOMINMAX
#endif
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>
#include <objbase.h>
#include <shobjidl.h>
#endif

#include "Game/Text/ColorCodes.hpp"
#include "UI/UIAnim.hpp"
#include "UI/UIChrome.hpp"
#include "UI/UITheme.hpp"
#include "UI/UIFonts.hpp"
#include "UI/UIIcons.hpp"

namespace zephyr::ui {

std::string licenseExpiryText(int64_t epochSeconds) {
    if (epochSeconds <= 0) {
        return "never";
    }
    const std::time_t when = static_cast<std::time_t>(epochSeconds);
    std::tm parts{};
#ifdef _WIN32
    if (localtime_s(&parts, &when) != 0) {
        return "unreadable";
    }
#else
    if (localtime_r(&when, &parts) == nullptr) {
        return "unreadable";
    }
#endif
    char buffer[32];
    return std::strftime(buffer, sizeof(buffer), "%Y-%m-%d", &parts) != 0 ? buffer : "unreadable";
}

namespace {

/// Returns by value: handing out a pointer into a local palette would leave the
/// caller with a dangling reference.
std::array<float, 4> colorFor(StatusKind kind) {
    const ThemePalette& p = zephyr::ui::activeTheme().palette;
    float c[4] = { p.textPrimary.x, p.textPrimary.y, p.textPrimary.z, p.textPrimary.w };
    switch (kind) {
    case StatusKind::Success:
        c[0] = p.checkOk.x; c[1] = p.checkOk.y; c[2] = p.checkOk.z; c[3] = p.checkOk.w;
        break;
    case StatusKind::Running:
        c[0] = p.success.x; c[1] = p.success.y; c[2] = p.success.z; c[3] = p.success.w;
        break;
    case StatusKind::Warning:
        c[0] = p.warning.x; c[1] = p.warning.y; c[2] = p.warning.z; c[3] = p.warning.w;
        break;
    case StatusKind::Error:
        c[0] = p.error.x; c[1] = p.error.y; c[2] = p.error.z; c[3] = p.error.w;
        break;
    case StatusKind::Idle:
        c[0] = p.textMuted.x; c[1] = p.textMuted.y; c[2] = p.textMuted.z; c[3] = p.textMuted.w;
        break;
    case StatusKind::Neutral:
        // keep the default (textPrimary)
        break;
    }
    return std::array<float, 4>{c[0], c[1], c[2], c[3]};
}

/// Sentence case for a label the caller wrote in lowercase. The panels mix
/// "State" and "state" between cards, and a property list that switches case
/// halfway down reads as unfinished. Only the first ASCII letter is touched, so
/// a number, a path or a proper noun passes through unchanged; "id" is the one
/// initialism worth spelling properly because it is a column header elsewhere.
std::string sentenceCase(const std::string& text) {
    if (text.empty()) {
        return text;
    }
    if (text == "id") {
        return "ID";
    }
    std::string out = text;
    if (out[0] >= 'a' && out[0] <= 'z') {
        out[0] = static_cast<char>(out[0] - 'a' + 'A');
    }
    return out;
}

} // namespace

std::string formatBytes(uint64_t bytes) {
    static const char* kUnits[] = {"B", "KB", "MB", "GB", "TB"};
    double value = static_cast<double>(bytes);
    int unit = 0;
    while (value >= 1024.0 && unit < 4) {
        value /= 1024.0;
        ++unit;
    }
    char buffer[48];
    if (unit == 0) {
        std::snprintf(buffer, sizeof(buffer), "%llu B", static_cast<unsigned long long>(bytes));
    } else {
        std::snprintf(buffer, sizeof(buffer), "%.1f %s", value, kUnits[unit]);
    }
    return buffer;
}

std::string formatDuration(uint64_t milliseconds) {
    if (milliseconds < 1000) {
        return std::to_string(milliseconds) + " ms";
    }
    if (milliseconds < 60000) {
        char buffer[32];
        std::snprintf(buffer, sizeof(buffer), "%.1f s", static_cast<double>(milliseconds) / 1000.0);
        return buffer;
    }
    const uint64_t totalSeconds = milliseconds / 1000;
    const uint64_t hours = totalSeconds / 3600;
    const uint64_t minutes = (totalSeconds % 3600) / 60;
    const uint64_t seconds = totalSeconds % 60;
    char buffer[48];
    std::snprintf(buffer, sizeof(buffer), "%lluh %llum %llus", static_cast<unsigned long long>(hours),
                  static_cast<unsigned long long>(minutes), static_cast<unsigned long long>(seconds));
    return buffer;
}

std::string formatDelay(uint64_t milliseconds) {
    if (milliseconds < 1000) {
        return std::to_string(milliseconds) + " ms";
    }
    char buffer[32];
    if (milliseconds % 1000 == 0) {
        std::snprintf(buffer, sizeof(buffer), "%llu s",
                      static_cast<unsigned long long>(milliseconds / 1000));
    } else {
        std::snprintf(buffer, sizeof(buffer), "%.1f s",
                      static_cast<double>(milliseconds) / 1000.0);
    }
    return buffer;
}

std::string formatClock(uint64_t milliseconds) {
    const uint64_t totalSeconds = milliseconds / 1000;
    return std::to_string(totalSeconds / 3600) + "h " + std::to_string((totalSeconds % 3600) / 60) +
           "m " + std::to_string(totalSeconds % 60) + "s";
}

std::string formatCount(uint64_t value) {
    if (value < 1000) {
        return std::to_string(value);
    }
    if (value < 1000000) {
        char buffer[32];
        std::snprintf(buffer, sizeof(buffer), "%.1fK", static_cast<double>(value) / 1000.0);
        return buffer;
    }
    char buffer[32];
    std::snprintf(buffer, sizeof(buffer), "%.2fM", static_cast<double>(value) / 1000000.0);
    return buffer;
}

std::string countLabel(uint64_t count, const std::string& singular,
                       const std::string& plural) {
    return countLabel(std::to_string(count), count, singular, plural);
}

std::string countLabel(const std::string& formatted, uint64_t count,
                       const std::string& singular, const std::string& plural) {
    const std::string& noun = count == 1 ? singular : (plural.empty() ? singular + "s" : plural);
    return formatted + " " + noun;
}

void statusDotSmall(StatusKind kind, const std::string& tooltip) {
    // A live dot breathes. It is the one thing on a page that says "this is
    // happening right now" without a word, and a static dot reads as a label
    // instead of a state. Only the running state pulses: idle and error do not
    // need to be animated to be noticed, and an error dot that throbs would be
    // actively annoying.
    if (kind == StatusKind::Running) {
        const float pulse = anim::pulse("status.running", 1.9f, 0.45f, 1.0f);
        const std::array<float, 4> colour = colorFor(kind);
        const ImVec2 pos = ImGui::GetCursorScreenPos();
        ImDrawList* draw = ImGui::GetWindowDrawList();
        const float centreY = pos.y + ImGui::GetTextLineHeight() * 0.5f;
        const float radius = 3.5f * pulse;
        draw->AddCircleFilled(ImVec2(pos.x + radius, centreY), radius,
                              ImGui::ColorConvertFloat4ToU32(
                                  ImVec4(colour[0], colour[1], colour[2], 0.35f + 0.5f * pulse)),
                              12);
        ImGui::Dummy(ImVec2(radius * 2.0f + 2.0f, ImGui::GetTextLineHeight()));
    } else {
        // A Font Awesome 7 mark rather than the Unicode bullet: the bullet is a
        // text glyph from whichever face the atlas resolved, so it changed shape
        // with the label font and read as a dot of inconsistent weight. The
        // mark says what the state is, not just that there is one.
        const char* mark = icon::Info;
        switch (kind) {
        case StatusKind::Success: mark = icon::Ok; break;
        case StatusKind::Error: mark = icon::Error; break;
        case StatusKind::Warning: mark = icon::Warning; break;
        case StatusKind::Running: mark = icon::Spinner; break;
        case StatusKind::Idle: mark = icon::CircleDot; break;
        case StatusKind::Neutral: mark = icon::CircleDot; break;
        }
        // Larger, like a real status LED next to its label. The glyph is drawn
        // at 0.85em in the status colour so the text beside it stays the loudest
        // thing on the row.
        ImFont* font = ImGui::GetFont();
        const float size = ImGui::GetFontSize() * 0.85f;
        const ImVec2 pos = ImGui::GetCursorScreenPos();
        const float y = pos.y + (ImGui::GetTextLineHeight() - size) * 0.5f;
        ImGui::GetWindowDrawList()->AddText(
            font, size, ImVec2(pos.x + 1.0f, y),
            ImGui::ColorConvertFloat4ToU32(
                ImVec4(colorFor(kind)[0], colorFor(kind)[1], colorFor(kind)[2], 1.0f)),
            mark);
        ImGui::Dummy(ImVec2(ImGui::CalcTextSize(mark).x + 2.0f, ImGui::GetTextLineHeight()));
    }
    if (!tooltip.empty()) {
        setTooltip(tooltip);
    }
}



void sectionHeader(const std::string& title, const std::string& hint) {
    sectionLabel(title, hint, SectionLevel::Card);
}

void sectionLabel(const std::string& title, const std::string& hint, SectionLevel level) {
    const ThemePalette& p = zephyr::ui::activeTheme().palette;
    const TextStyle style = level == SectionLevel::Page
                                ? TextStyle::H1
                                : (level == SectionLevel::Card ? TextStyle::H2
                                                               : TextStyle::Caption);
    // Both halves of a section header share one baseline (PRD §5.3). The title
    // and the hint are different sizes, so their baselines are aligned by
    // ascent, not by lining up the bottom of the two line boxes. The title line
    // is closed before the hint is placed: with SameLine() + SetCursorPosY()
    // the line bookkeeping keeps the title's origin, and a second item on that
    // row would be drawn back at the top of the title (the header subtitle used
    // to do exactly that).
    float titleAscent = 0.0f;
    ImVec2 titleMin;
    ImVec2 titleMax;
    {
        TextStyleScope scope(style);
        ImGui::PushStyleColor(ImGuiCol_Text, ImVec4(p.textPrimary.x, p.textPrimary.y, p.textPrimary.z, 1.0f));
        ImGui::TextUnformatted(title.c_str());
        titleAscent = ImGui::GetFontBaked()->Ascent;
        titleMin = ImGui::GetItemRectMin();
        titleMax = ImGui::GetItemRectMax();
        ImGui::PopStyleColor();
    }
    if (!hint.empty()) {
        ImGui::NewLine();
        TextStyleScope caption(TextStyle::Caption);
        const float captionAscent = ImGui::GetFontBaked()->Ascent;
        ImGui::SetCursorScreenPos(ImVec2(
            titleMax.x + ImGui::GetStyle().ItemSpacing.x, titleMin.y + titleAscent - captionAscent));
        ImGui::PushStyleColor(ImGuiCol_Text, ImVec4(p.textMuted.x, p.textMuted.y, p.textMuted.z, 1.0f));
        ImGui::TextUnformatted(hint.c_str());
        ImGui::PopStyleColor();
    }
    if (level == SectionLevel::Page) {
        ImGui::Separator();
    }
}

void propertyRow(const std::string& key, const std::string& value) {
    propertyRow(key, value, StatusKind::Neutral);
}

void propertyRow(const std::string& key, const std::string& value, StatusKind kind) {
    const std::string label = sentenceCase(key);
    const float rowStart = ImGui::GetCursorPosX();
    const float width = ImGui::GetContentRegionAvail().x;
    const ImVec4 valueColour = statusColor(kind);
    const ThemePalette& p = zephyr::ui::activeTheme().palette;
    ImGui::PushStyleColor(ImGuiCol_Text, ImVec4(p.textMuted.x, p.textMuted.y, p.textMuted.z, 1.0f));
    ImGui::TextUnformatted(label.c_str());
    ImGui::PopStyleColor();
    const float gap = ImGui::GetStyle().ItemSpacing.x;
    const float labelWidth = std::clamp(ImGui::CalcTextSize(label.c_str()).x + space(3),
                                        96.0f, std::max(96.0f, width * 0.46f));
    const float valueBudget = std::max(1.0f, width - labelWidth - gap);
    const float textWidth = ImGui::CalcTextSize(value.c_str()).x;
    ImGui::SameLine();
    ImGui::SetCursorPosX(rowStart + labelWidth + gap +
                         std::max(0.0f, valueBudget - std::min(valueBudget, textWidth)));
    textEllipsized(value, valueBudget, kind);
}

bool confirmAction(const char* id, bool& open, const std::string& title,
                   const std::string& body, const std::string& confirmLabel) {
    const std::string popupId = std::string(id) + "##confirm_action";
    if (open) {
        ImGui::OpenPopup(popupId.c_str());
        open = false;
    }
    const ImGuiViewport* viewport = ImGui::GetMainViewport();
    ImGui::SetNextWindowPos(
        ImVec2(viewport->GetCenter().x, viewport->GetCenter().y), ImGuiCond_Appearing,
        ImVec2(0.5f, 0.5f));
    bool confirmed = false;
    if (ImGui::BeginPopupModal(popupId.c_str(), nullptr,
                               ImGuiWindowFlags_AlwaysAutoResize |
                                   ImGuiWindowFlags_NoSavedSettings | ImGuiWindowFlags_NoMove)) {
        sectionLabel(title, {}, SectionLevel::Card);
        ImGui::PushTextWrapPos(ImGui::GetFontSize() * 26.0f);
        ImGui::TextUnformatted(body.c_str());
        ImGui::PopTextWrapPos();
        ImGui::Dummy(ImVec2(0.0f, space(1)));
        const ThemePalette& p = zephyr::ui::activeTheme().palette;
        // A decision's buttons sit together at the right edge, destructive last:
        // a Cancel/Do pair split across the dialog is the layout that makes a
        // user click the wrong one. Widths come from the labels, not literals,
        // so a longer confirm label cannot clip or overflow a narrow modal.
        const ImGuiStyle& style = ImGui::GetStyle();
        const float cancelWidth = ImGui::CalcTextSize("Cancel").x + style.FramePadding.x * 2.0f +
                                  space(4);
        const float confirmWidth = ImGui::CalcTextSize(confirmLabel.c_str()).x +
                                   style.FramePadding.x * 2.0f + space(4);
        const float buttonsWidth = cancelWidth + confirmWidth + style.ItemSpacing.x;
        const float start = ImGui::GetCursorPosX() +
                            std::max(0.0f, ImGui::GetContentRegionAvail().x - buttonsWidth);
        ImGui::SetCursorPosX(start);
        if (ImGui::Button("Cancel", ImVec2(cancelWidth, 0.0f))) {
            ImGui::CloseCurrentPopup();
        }
        ImGui::SameLine();
        ImGui::PushStyleColor(ImGuiCol_Button, ImVec4(p.error.x, p.error.y, p.error.z, 0.22f));
        ImGui::PushStyleColor(ImGuiCol_ButtonHovered,
                              ImVec4(p.error.x, p.error.y, p.error.z, 0.34f));
        ImGui::PushStyleColor(ImGuiCol_ButtonActive,
                              ImVec4(p.error.x, p.error.y, p.error.z, 0.42f));
        ImGui::PushStyleColor(ImGuiCol_Text, ImVec4(p.error.x, p.error.y, p.error.z, 1.0f));
        if (ImGui::Button(confirmLabel.c_str(), ImVec2(confirmWidth, 0.0f))) {
            confirmed = true;
            ImGui::CloseCurrentPopup();
        }
        ImGui::PopStyleColor(4);
        ImGui::EndPopup();
    }
    return confirmed;
}

void badge(const std::string& text, StatusKind kind) {
    const std::array<float, 4> color = colorFor(kind);
    const ThemePalette& p = zephyr::ui::activeTheme().palette;
    static_cast<void>(p);
    // A badge is a compact pill: rounded, but not with the full control radius,
    // which on a two-pixel-tall chip reads as a lozenge. It derives from the one
    // theme value rather than a second hardcoded number, so a theme change still
    // moves every badge with it (PRD §6.1: rounding lives in one place).
    const float badgeRounding = std::max(4.0f, activeTheme().rounding * 0.55f);
    // Height follows the font so a scaled or DPI-changed font cannot clip the
    // glyphs out of the pill (PRD §6.2).
    const float padY = std::max(2.0f, ImGui::GetFontSize() * 0.14f);
    const float padX = std::max(7.0f, ImGui::GetFontSize() * 0.50f);
    ImGui::PushStyleColor(ImGuiCol_Button, ImVec4(color[0], color[1], color[2], 0.14f));
    ImGui::PushStyleColor(ImGuiCol_ButtonHovered, ImVec4(color[0], color[1], color[2], 0.22f));
    ImGui::PushStyleColor(ImGuiCol_Text, ImVec4(color[0], color[1], color[2], 1.0f));
    ImGui::PushStyleVar(ImGuiStyleVar_FramePadding, ImVec2(padX, padY));
    ImGui::PushStyleVar(ImGuiStyleVar_FrameRounding, badgeRounding);
    ImGui::PushID(text.c_str());
    ImGui::Button(text.c_str(), ImVec2(0.0f, 0.0f));
    ImGui::PopID();
    ImGui::PopStyleVar(2);
    ImGui::PopStyleColor(3);
}

bool searchInput(const std::string& id, std::string& query, const std::string& placeholder) {
    ImGui::PushID(id.c_str());
    const std::string before = query;

    // As wide as the row allows, up to the 240 it has always been. A fixed 240
    // overflows a narrow toolbar and the box is then clipped by the window edge,
    // which reads as a broken control rather than as a small window. The Clear
    // width comes from its label, so the field budget matches the button drawn.
    const float clearWidth = ImGui::CalcTextSize("Clear").x + space(4);
    const float fieldWidth = ImGui::GetContentRegionAvail().x - clearWidth -
                             ImGui::GetStyle().ItemSpacing.x;
    ImGui::SetNextItemWidth(std::clamp(fieldWidth, 1.0f, space(60)));
    char buffer[256];
    const size_t length = std::min(query.size(), sizeof(buffer) - 1);
    std::memcpy(buffer, query.c_str(), length);
    buffer[length] = '\0';

    // Live: the query updates on every keystroke, not only on Enter. Enter still
    // works (the field is not a form), but a search box that needs a key press to
    // filter is the thing users keep reporting as "it doesn't search as I type".
    // The hint is drawn inside the field, not only offered as a tooltip: a search
    // box with no visible hint is an empty box, and the hint is the only thing
    // that says what it searches. This is what every textField here does; the
    // search box was the one control that kept its hint to itself.
    ImGui::InputTextWithHint("##search", placeholder.c_str(), buffer, sizeof(buffer));
    query = buffer;
    if (ImGui::IsItemHovered() && ImGui::IsMouseClicked(0)) {
        ImGui::SetKeyboardFocusHere(-1);
    }
    // The hint has to hang off the field itself. Attaching it after the Clear
    // button is what used to leave a stray "Search messages" tooltip floating
    // over the wrong widget.
    if (!placeholder.empty()) {
        setTooltip(query.empty() ? placeholder : query);
    }
    ImGui::SameLine();
    // Frame height + theme rounding + padding come from the style, so this
    // Clear button cannot drift from motionButton/actionButton rows: its
    // content height (GetTextLineHeight + 2*FramePadding.y) is exactly
    // ImGui::GetFrameHeight(). motionButton itself lives in UIChrome.cpp and
    // UIChrome includes UIWidgets, so the frame-height metric is the shared
    // contract rather than a second implementation.
    ImGui::BeginDisabled(query.empty());
    if (ImGui::Button("Clear", ImVec2(clearWidth, ImGui::GetFrameHeight()))) {
        query.clear();
    }
    ImGui::EndDisabled();
    ImGui::PopID();
    return before != query;
}

namespace {

/// Buffer size for a text field. It has to hold the longest thing anyone pastes
/// into one: a provider token record (`CODE|TOKEN|MAC|RID|PLATFORM|VID`) is
/// 500-600 characters, and 256 silently truncated it — the pasted token lost
/// its last four characters and the bot failed to log in with no clue why.
/// 4096 is one page of stack per field, which costs nothing and leaves room for
/// a future record shape without another truncation bug.
constexpr size_t kFieldBuffer = 4096;

/// Straight linear blend between two colours.
///
/// ImGui 1.93 dropped `ImLerp` for `ImVec4` (the only form left is the scalar
/// one), and a toggle whose track and knob move needs one. Four lines here beat
/// pulling in `imgui_internal.h` for a maths helper.
ImVec4 mixColor(const ImVec4& from, const ImVec4& to, float t) {
    return ImVec4(from.x + (to.x - from.x) * t, from.y + (to.y - from.y) * t,
                  from.z + (to.z - from.z) * t, from.w + (to.w - from.w) * t);
}

} // namespace

template <size_t N>
static char* seedBuffer(const std::string& value, char (&buffer)[N]) {
    // Copies the string into a real buffer ImGui can own.
    //
    // Two things are deliberately not done. The buffer is not the string's own
    // memory, so ImGui can neither write past the string's size nor reallocate
    // it underneath itself. And the string is never resized by having bytes
    // written into it, which is precisely what went wrong before: writing into
    // a std::string's buffer without changing its size produces a string that
    // still reads as empty, so a form could show typed text and still refuse to
    // accept it.
    const size_t length = std::min(value.size(), N - 1);
    std::memcpy(buffer, value.data(), length);
    buffer[length] = '\0';
    return buffer;
}

bool textField(const std::string& id, std::string& value, const std::string& placeholder,
               ImGuiInputTextFlags flags, float width) {
    ImGui::PushID(id.c_str());
    if (width >= 0.0f) {
        ImGui::SetNextItemWidth(width);
    }
    char buffer[kFieldBuffer];
    seedBuffer(value, buffer);
    // The hint overload only exists without flags, and there is exactly one hint
    // in this app that needs flags (the password), so the two paths are spelled
    // out rather than unified behind a sentinel that would have to be documented.
    const bool edited =
        placeholder.empty()
            ? ImGui::InputText("##field", buffer, sizeof(buffer), flags)
            : ImGui::InputTextWithHint("##field", placeholder.c_str(), buffer, sizeof(buffer), flags);
    if (edited || (flags & ImGuiInputTextFlags_EnterReturnsTrue) != 0) {
        // Assigning is what makes the value visible to everything downstream. Not
        // writing into value's own buffer.
        value.assign(buffer);
    }
    ImGui::PopID();
    return edited;
}

bool passwordField(const std::string& id, std::string& value, const std::string& placeholder,
                   float width) {
    return textField(id, value, placeholder, ImGuiInputTextFlags_Password, width);
}

bool textArea(const std::string& id, std::string& value, const ImVec2& size,
              ImGuiInputTextFlags flags) {
    ImGui::PushID(id.c_str());
    // A big stack buffer, not 4x a line: a licence envelope or a pasted token
    // list can be long, and a truncated paste is silent.
    char buffer[kFieldBuffer * 4];
    seedBuffer(value, buffer);
    const bool edited = ImGui::InputTextMultiline("##area", buffer, sizeof(buffer), size, flags);
    if (edited) {
        value.assign(buffer);
    }
    ImGui::PopID();
    return edited;
}


std::string ellipsize(std::string_view text, float maxWidth, ImFont* font) {
    std::string out(text);
    if (out.empty() || maxWidth <= 0.0f) {
        return out;
    }
    ImFont* face = font != nullptr ? font : ImGui::GetFont();
    const float size = ImGui::GetFontSize();
    // CalcTextSize's fourth argument is a font *size*, not a font, so measuring
    // in another face goes through the font itself. This is what lets a
    // caller ellipsise in the bold face it actually draws with.
    const auto measure = [face, size](const std::string& value) {
        return face->CalcTextSizeA(size, FLT_MAX, 0.0f, value.c_str());
    };
    // Measuring the ellipsis itself is enough to know there is no room for
    // anything. If it does not fit, an empty cell is better than a row of dots.
    const std::string dots = "...";
    if (measure(dots).x > maxWidth) {
        return {};
    }
    if (measure(out).x <= maxWidth) {
        return out;
    }
    // Cut from the end. Binary search would be tidier, but strings here are short
    // (a world name, a file name) and this runs once per visible cell, not once
    // per row in the model.
    while (out.size() > 1 && measure(out + dots).x > maxWidth) {
        out.pop_back();
    }
    out += dots;
    return out;
}

void textEllipsized(std::string_view text, float maxWidth, StatusKind kind) {
    const std::string shown = ellipsize(text, maxWidth);
    if (shown.empty() && !text.empty()) {
        // No room for even an ellipsis. Draw nothing rather than a row of dots,
        // and keep the tooltip so the value is still reachable.
        ImGui::Dummy(ImVec2(0.0f, ImGui::GetTextLineHeight()));
        if (ImGui::IsItemHovered()) {
            setTooltip(std::string(text));
        }
        return;
    }
    coloredText(shown, kind);
    // The tooltip is the other half of G-6: the ellipsis says "there is more",
    // and this is the "more".
    if (shown != text && ImGui::IsItemHovered()) {
        setTooltip(std::string(text));
    }
}

void textEllipsizedCurrent(std::string_view text, StatusKind kind) {
    textEllipsized(text, ImGui::GetContentRegionAvail().x, kind);
}

void coloredText(const std::string& text, StatusKind kind, bool wrap) {
    const ImVec4 color = statusColor(kind);
    if (wrap) {
        ImGui::PushStyleColor(ImGuiCol_Text, color);
        ImGui::TextWrapped("%s", text.c_str());
        ImGui::PopStyleColor();
        return;
    }
    ImGui::TextColored(color, "%s", text.c_str());
    if (ImGui::IsItemHovered()) {
        setTooltip(text);
    }
}

ImVec4 statusColor(StatusKind kind) {
    const std::array<float, 4> color = colorFor(kind);
    return ImVec4(color[0], color[1], color[2], 1.0f);
}

void mutedText(const std::string& text, bool wrap) {
    const ThemePalette& p = zephyr::ui::activeTheme().palette;
    if (wrap) {
        // Wrapping against the current window's content edge, which inside a
        // card is the card's own width: a half-width card clips an unwrapped
        // sentence at its border, mid-word.
        ImGui::PushTextWrapPos(0.0f);
    }
    ImGui::TextColored(ImVec4(p.textMuted.x, p.textMuted.y, p.textMuted.z, 1.0f), "%s", text.c_str());
    if (wrap) {
        ImGui::PopTextWrapPos();
    }
}




namespace {

/// One UTF-8 codepoint. Returns the byte count (1 for an invalid byte, which
/// is reported as U+FFFD so the caller treats it as ordinary text).
int decodeUtf8(const char* p, const char* end, char32_t& cp) {
    const auto byte = [](const char* q) { return static_cast<unsigned char>(*q); };
    const unsigned char b0 = byte(p);
    if (b0 < 0x80) {
        cp = b0;
        return 1;
    }
    int len = 0;
    char32_t value = 0;
    if ((b0 & 0xE0) == 0xC0) {
        len = 2;
        value = b0 & 0x1F;
    } else if ((b0 & 0xF0) == 0xE0) {
        len = 3;
        value = b0 & 0x0F;
    } else if ((b0 & 0xF8) == 0xF0) {
        len = 4;
        value = b0 & 0x07;
    } else {
        cp = 0xFFFD;
        return 1;
    }
    if (p + len > end) {
        cp = 0xFFFD;
        return 1;
    }
    for (int i = 1; i < len; ++i) {
        const unsigned char b = byte(p + i);
        if ((b & 0xC0) != 0x80) {
            cp = 0xFFFD;
            return 1;
        }
        value = (value << 6) | (b & 0x3F);
    }
    cp = value;
    return len;
}

/// Codepoints the game paints as pictures instead of text: Unicode
/// pictographs/dingbats, the private-use blocks Growtopia's growmoji live in,
/// and their supplementary planes.
bool isEmojiCodepoint(char32_t cp) {
    return (cp >= 0x1F000 && cp <= 0x1FAFF) || (cp >= 0x2600 && cp <= 0x27BF) ||
           (cp >= 0xE000 && cp <= 0xF8FF) || (cp >= 0xF0000 && cp <= 0x10FFFD);
}

/// Texture for an emoji codepoint. ponytail: no emoji atlas is resident yet,
/// so this is always invalid and the painter leaves the codepoint to the font
/// (.notdef). Return a texture here once an emoji atlas cache exists and the
/// AddImage branch below starts drawing.
ImTextureID emojiTextureFor(char32_t codepoint) {
    (void)codepoint;
    return ImTextureID_Invalid;
}

} // namespace

void worldSelectMenu(bot::Bot& bot, std::string& worldName, std::string& status) {
    ImGui::PushID(static_cast<int>(bot.id()));
    ImGui::PushStyleColor(ImGuiCol_ChildBg, IM_COL32(12, 45, 62, 255));
    ImGui::PushStyleColor(ImGuiCol_Border, IM_COL32(61, 111, 134, 255));
    ImGui::PushStyleColor(ImGuiCol_Text, IM_COL32(241, 247, 252, 255));
    ImGui::PushStyleColor(ImGuiCol_FrameBg, IM_COL32(32, 71, 91, 255));
    ImGui::PushStyleColor(ImGuiCol_ButtonHovered, IM_COL32(66, 106, 127, 255));
    ImGui::PushStyleColor(ImGuiCol_ButtonActive, IM_COL32(35, 72, 90, 255));
    ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(space(4), space(3)));
    if (ImGui::BeginChild("world_select", ImVec2(0, 0),
                         ImGuiChildFlags_Borders | ImGuiChildFlags_AutoResizeY)) {
        const bool joining = bot.state() == bot::BotState::EnteringWorld;
        const auto enter = [&](const std::string& name) {
            if (name.empty()) return;
            const auto result = bot.warp(name);
            status = result.isOk() ? std::string{} : result.error().toString();
        };
        sectionHeader("World Name");
        char input[33]{};
        worldName.copy(input, sizeof(input) - 1);
        const char* enterLabel = joining ? "Entering..." : "Enter";
        const float enterWidth = ImGui::CalcTextSize(enterLabel).x + space(6);
        ImGui::SetNextItemWidth(-enterWidth - ImGui::GetStyle().ItemSpacing.x);
        ImGui::BeginDisabled(joining);
        const bool submit = ImGui::InputTextWithHint("##world_name", "Enter a world name",
                                                    input, sizeof(input),
                                                    ImGuiInputTextFlags_EnterReturnsTrue);
        worldName = input;
        ImGui::SameLine();
        ImGui::PushStyleColor(ImGuiCol_Button, IM_COL32(35, 90, 119, 255));
        ImGui::BeginDisabled(worldName.find_first_not_of(" \t") == std::string::npos);
        const bool clicked = ImGui::Button(enterLabel, ImVec2(enterWidth, 0));
        ImGui::EndDisabled();
        ImGui::PopStyleColor();
        if (!joining && (submit || clicked)) enter(worldName);

        const auto menu = bot.worldMenu();
        const auto section = [&](const char* title, const std::vector<std::string>& worlds,
                                 ImU32 color) {
            if (worlds.empty()) return;
            ImGui::PushID(title);
            ImGui::Spacing();
            sectionHeader(title);
            ImGui::PushStyleColor(ImGuiCol_Button, color);
            const float maxWidth = ImGui::GetContentRegionAvail().x;
            const float right = ImGui::GetCursorScreenPos().x + maxWidth;
            for (size_t i = 0; i < worlds.size(); ++i) {
                const auto& name = worlds[i];
                const auto label = ellipsize(name, std::min(maxWidth * 0.8f, space(38)));
                if (i != 0 && ImGui::GetItemRectMax().x + ImGui::GetStyle().ItemSpacing.x +
                        ImGui::CalcTextSize(label.c_str()).x + ImGui::GetStyle().FramePadding.x * 2 <
                        right) {
                    ImGui::SameLine();
                }
                ImGui::PushID(static_cast<int>(i));
                if (ImGui::Button(label.c_str())) {
                    worldName = name;
                    enter(name);
                }
                if (label != name) setTooltip(name);
                ImGui::PopID();
            }
            ImGui::PopStyleColor();
            ImGui::PopID();
        };
        section("Top Worlds", menu.top, IM_COL32(106, 59, 127, 255));
        section("My Worlds", menu.owned, IM_COL32(26, 108, 76, 255));
        section("Recently Visited Worlds", menu.recent, IM_COL32(71, 94, 115, 255));
        ImGui::EndDisabled();
        if (!status.empty()) growtopiaText(status, IM_COL32(255, 214, 136, 255));
    }
    ImGui::EndChild();
    ImGui::PopStyleVar();
    ImGui::PopStyleColor(6);
    ImGui::PopID();
}

bool growtopiaText(const std::string& text, ImU32 base, float maxWidth) {
    ImFont* font = ImGui::GetFont();
    const float fontSize = ImGui::GetFontSize();
    ImDrawList* draw = ImGui::GetWindowDrawList();
    const ImVec2 origin = ImGui::GetCursorScreenPos();
    const float lineHeight = ImGui::GetTextLineHeight();

    // Two modes. `maxWidth` > 0 draws one line cut at that width; 0 wraps at the
    // content width. The console's column grid needs the first — a wrapped
    // record would push every row below it out of alignment with its timestamp —
    // while the bot log view wants the second.
    const bool oneLine = maxWidth > 0.0f;
    const float right =
        origin.x + (oneLine ? maxWidth : ImGui::GetContentRegionAvail().x);

    // One line cuts with a trailing "...", so the room for it is reserved up
    // front: cutting first and adding the dots after would overflow the column
    // by their width. This is exactly what UIWidgets::ellipsize reserves, so a
    // long coloured line is as wide as a long plain one.
    const char* const dots = "...";
    const float dotsWidth =
        oneLine ? font->CalcTextSizeA(fontSize, FLT_MAX, 0.0f, dots, dots + 3).x : 0.0f;

    float x = origin.x;
    float y = origin.y;
    float usedWidth = 0.0f;
    bool cut = false;
    const auto wrap = [&]() {
        usedWidth = std::max(usedWidth, x - origin.x);
        x = origin.x;
        y += lineHeight;
    };

    // Draws [begin, end) at (x, y), splitting at emoji codepoints: text goes
    // through AddText, an emoji with a resident texture through AddImage as a
    // lineHeight square, and the cursor advances past it. An emoji with no
    // texture stays in the text (font .notdef) instead of vanishing.
    const auto drawInline = [&](const char* begin, const char* end, ImU32 colour) {
        const char* p = begin;
        while (p < end) {
            const char* emojiAt = nullptr;
            const char* emojiEnd = nullptr;
            ImTextureID emojiTexture = ImTextureID_Invalid;
            for (const char* q = p; q < end;) {
                char32_t cp = 0;
                const int len = decodeUtf8(q, end, cp);
                if (isEmojiCodepoint(cp)) {
                    ImTextureID texture = emojiTextureFor(cp);
                    if (texture != ImTextureID_Invalid) {
                        emojiAt = q;
                        emojiEnd = q + len;
                        // Swallow a following variation selector with the emoji.
                        if (emojiEnd < end) {
                            char32_t selector = 0;
                            const int selectorLen = decodeUtf8(emojiEnd, end, selector);
                            if (selector == 0xFE0F) {
                                emojiEnd += selectorLen;
                            }
                        }
                        emojiTexture = texture;
                        break;
                    }
                }
                q += len;
            }
            const char* textEnd = emojiAt != nullptr ? emojiAt : end;
            if (textEnd > p) {
                draw->AddText(font, fontSize, ImVec2(x, y), colour, p, textEnd);
                x += font->CalcTextSizeA(fontSize, FLT_MAX, 0.0f, p, textEnd).x;
            }
            if (emojiAt == nullptr) {
                break;
            }
            draw->AddImage(ImTextureRef(emojiTexture), ImVec2(x, y),
                           ImVec2(x + lineHeight, y + lineHeight), ImVec2(0.0f, 0.0f),
                           ImVec2(1.0f, 1.0f));
            x += lineHeight;
            p = emojiEnd;
        }
    };

    for (const game::ColorRun& run : game::colorRuns(text)) {
        if (cut) {
            break;
        }
        const ImU32 colour =
            run.colored ? IM_COL32((run.rgb >> 16) & 0xFF, (run.rgb >> 8) & 0xFF, run.rgb & 0xFF, 255)
                        : base;
        const char* cursor = run.text.data();
        const char* const runEnd = cursor + run.text.size();

        if (oneLine) {
            // One slice per run: what fits, then stop. A newline inside a record
            // ends the row for the same reason a wrap does — one record, one row.
            const char* const newline =
                static_cast<const char*>(std::memchr(cursor, '\n', run.text.size()));
            const char* const segmentEnd = newline != nullptr ? newline : runEnd;

            const char* fits = cursor;
            if (segmentEnd > cursor) {
                // CalcTextSizeA's `max_width` is a clipper, not a wrapper: it
                // stops before the glyph that would reach the limit and reports
                // where it stopped, which is the cut this mode needs.
                font->CalcTextSizeA(fontSize, right - x - dotsWidth, 0.0f, cursor, segmentEnd, &fits);
            }
            if (fits > cursor) {
                drawInline(cursor, fits, colour);
            }
            if (fits < segmentEnd || newline != nullptr) {
                cut = true;
            }
            continue;
        }

        while (cursor < runEnd) {
            // An explicit newline is a hard break; a wrap is a soft one. The
            // soft break's blank is eaten, which is what ImGui's own wrapper
            // does with `ImTextCalcWordWrapNextLineStart`.
            const char* const hardBreak =
                static_cast<const char*>(std::memchr(cursor, '\n',
                                                    static_cast<std::size_t>(runEnd - cursor)));
            const char* const segmentEnd = hardBreak != nullptr ? hardBreak : runEnd;

            while (cursor < segmentEnd) {
                const char* breakAt =
                    font->CalcWordWrapPosition(fontSize, cursor, segmentEnd, right - x);
                if (breakAt <= cursor) {
                    // Not even one glyph fits: let this segment overflow, which
                    // is what the font's own wrapper does rather than looping.
                    breakAt = segmentEnd;
                }
                drawInline(cursor, breakAt, colour);
                cursor = breakAt;
                if (cursor < segmentEnd) {
                    wrap();
                    while (cursor < segmentEnd && *cursor == ' ') {
                        ++cursor;
                    }
                }
            }

            if (hardBreak != nullptr) {
                wrap();
                cursor = hardBreak + 1;
            }
        }
    }

    if (cut && x + dotsWidth <= right) {
        // In `base`, not the last run's colour: the dots are the view saying
        // "there is more", not part of what the server coloured. Skipped when
        // the column is too narrow for them, which is what ellipsize() does too.
        draw->AddText(font, fontSize, ImVec2(x, y), base, dots, dots + 3);
        x += dotsWidth;
    }

    // The item's height is what the caller's cursor has to advance by, and its
    // width is the text's: nothing here goes through ImGui's item system, so a
    // zero-height dummy would let the next line overlap this one.
    ImGui::Dummy(ImVec2(std::min(std::max(0.0f, right - origin.x),
                                std::max(usedWidth, x - origin.x)), y - origin.y + lineHeight));
    return cut;
}

bool beginCard(const std::string& id, const std::string& title, float width,
               std::optional<float> height) {
    const ThemePalette& p = zephyr::ui::activeTheme().palette;
    ImGui::PushID(id.c_str());
    ImGui::PushStyleColor(ImGuiCol_ChildBg,
                          ImVec4(p.surface.x, p.surface.y, p.surface.z, 1.0f));
    ImGui::PushStyleColor(ImGuiCol_Border,
                          ImVec4(p.border.x, p.border.y, p.border.z, 0.72f));
    const ImVec2 padding = ImGui::GetStyle().WindowPadding;
    ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, padding);

    // A content-sized child window, not a group with a rect hand-drawn behind it.
    //
    // Three properties come out of that which the group version could not have:
    //
    //   * GetContentRegionAvail() inside the card is the card's own width, so a
    //     right-aligned row (propertyRow) lands on the card's edge instead of the
    //     window's. That is the whole reason a half-width card is possible.
    //   * A child window is one item, so SameLine() between two cards is a row of
    //     cards and the shorter one does not drag the taller one around. A group
    //     is not an item until something is drawn into it, so SameLine() after
    //     one would have pulled the next card's *title* onto the previous line.
    //   * AutoResizeY makes the box follow its contents, which is exactly what
    //     the old group was written for: a zero-height child takes the whole
    //     remaining panel, so the first card in a column used to come out panel
    //     tall and every card after it got four pixels.
    //
    // It also drops the ChannelsSplit() the group version needed to paint its
    // fill under its own content. Channels cannot nest on one draw list, and an
    // ImGui table splits the same draw list, so a card drawn from inside a table
    // cell used to be an assertion in a debug build. Nothing here splits.
    //
    // AlwaysAutoResize alongside AutoResizeY is deliberate: without it the child
    // keeps last frame's height and a row that just appeared is clipped for a
    // frame, which inside a scrolling parent reads as a flicker.
    ImGuiChildFlags childFlags = ImGuiChildFlags_Borders | ImGuiChildFlags_AlwaysUseWindowPadding;
    ImGuiWindowFlags windowFlags = ImGuiWindowFlags_None;
    if (height) {
        windowFlags = ImGuiWindowFlags_NoScrollbar | ImGuiWindowFlags_NoScrollWithMouse;
    } else {
        childFlags |= ImGuiChildFlags_AutoResizeY | ImGuiChildFlags_AlwaysAutoResize;
    }
    const bool open = ImGui::BeginChild(height ? id.c_str() : "##card", ImVec2(width, height.value_or(0.0f)),
                                        childFlags, windowFlags);
    if (open && !title.empty()) {
        const ImVec2 windowPos = ImGui::GetWindowPos();
        const float headerHeight = ImGui::GetTextLineHeight() + space(3);
        ImGui::GetWindowDrawList()->AddRectFilled(
            windowPos, ImVec2(windowPos.x + ImGui::GetWindowWidth(), windowPos.y + headerHeight),
            ImGui::GetColorU32(p.surfaceActive));
        ImGui::PushStyleColor(ImGuiCol_Text, p.textPrimary);
        {
            TextStyleScope heading(TextStyle::H2);
            const float textWidth = ImGui::CalcTextSize(title.c_str()).x;
            const float textHeight = ImGui::GetTextLineHeight();
            const float x = windowPos.x + (ImGui::GetWindowWidth() - textWidth) * 0.5f;
            const float y = windowPos.y + (headerHeight - textHeight) * 0.5f;
            ImGui::SetCursorScreenPos(ImVec2(x, y));
            ImGui::TextUnformatted(title.c_str());
        }
        ImGui::PopStyleColor();
        ImGui::SetCursorScreenPos(ImVec2(windowPos.x + padding.x,
                                         windowPos.y + headerHeight + space(2)));
    }
    return open;
}

void endCard() {
    // Unconditional: BeginChild pushes a window whatever it returned, and every
    // caller calls this even when beginCard() reported the card as clipped.
    ImGui::EndChild();
    ImGui::PopStyleVar();
    ImGui::PopStyleColor(2);
    ImGui::PopID();
}

namespace {

/// Track size derived from the frame height so the switch tracks DPI: a fixed
/// 34x18 track against a frame that ScaleAllSizes grew to 42px at 150% made
/// the knob visibly undersized next to its own label.
float toggleTrackHeight() { return ImGui::GetFrameHeight() * 0.64f; }
float toggleTrackWidth() { return toggleTrackHeight() * 1.9f; }

/// Draws a sentence wrapped to `maxWidth` and centred line by line.
///
/// ImGui's own wrap keeps the block flush with the left edge, so a hint that
/// had to wrap came out ragged: the first line started at the edge and the
/// rest followed it. Wrapping here and centring each line makes a two-line
/// hint read as one block, which is what it is.
void drawCentredWrapped(const std::string& text, float maxWidth) {
    if (text.empty()) {
        return;
    }
    const float windowWidth = ImGui::GetContentRegionAvail().x;
    if (ImGui::CalcTextSize(text.c_str()).x <= maxWidth) {
        ImGui::SetCursorPosX((windowWidth - ImGui::CalcTextSize(text.c_str()).x) * 0.5f);
        ImGui::TextUnformatted(text.c_str());
        return;
    }
    // Greedy word wrap. The words are kept in order and the spaces that
    // separated them are dropped, so the wrapped text reads exactly like the
    // original sentence.
    std::vector<std::string> lines;
    std::string line;
    size_t pos = 0;
    while (pos < text.size()) {
        const size_t space = text.find(' ', pos);
        const std::string word = text.substr(pos, space == std::string::npos ? std::string::npos
                                                                             : space - pos);
        const std::string candidate = line.empty() ? word : line + " " + word;
        if (!line.empty() && ImGui::CalcTextSize(candidate.c_str()).x > maxWidth) {
            lines.push_back(line);
            line = word;
        } else {
            line = candidate;
        }
        if (space == std::string::npos) {
            break;
        }
        pos = space + 1;
    }
    if (!line.empty()) {
        lines.push_back(line);
    }
    for (const std::string& text_line : lines) {
        const float lineWidth = ImGui::CalcTextSize(text_line.c_str()).x;
        ImGui::SetCursorPosX((windowWidth - lineWidth) * 0.5f);
        ImGui::TextUnformatted(text_line.c_str());
    }
}

} // namespace

float toggleSwitchWidth(const std::string& label) {
    return ImGui::CalcTextSize(label.c_str()).x + space(2) + toggleTrackWidth();
}

bool toggleSwitch(const std::string& id, const std::string& label, bool& value, float width) {
    const ThemePalette& p = zephyr::ui::activeTheme().palette;
    const float rowHeight = ImGui::GetFrameHeight();
    const float trackWidth = toggleTrackWidth();
    const float trackHeight = toggleTrackHeight();
    const float trackRadius = trackHeight * 0.5f;
    const float origin = ImGui::GetCursorScreenPos().x;
    const float rowWidth =
        width > 0.0f ? width : std::max(1.0f, ImGui::GetContentRegionAvail().x);

    ImGui::PushID(id.c_str());
    // One invisible button over the whole row is what makes the label part of the
    // control: a user who clicks the words expects the switch to move.
    const bool pressed = ImGui::InvisibleButton("##row", ImVec2(rowWidth, rowHeight));
    const bool hovered = ImGui::IsItemHovered();
    bool changed = false;
    if (pressed) {
        value = !value;
        changed = true;
    }

    ImDrawList* draw = ImGui::GetWindowDrawList();
    const ImVec2 cursor = ImGui::GetItemRectMin();
    const float textY = cursor.y + (rowHeight - ImGui::GetFontSize()) * 0.5f;
    // BeginDisabled() multiplies GetStyle().Alpha, and InvisibleButton above
    // still reports press through the disabled path -- the switch is not
    // interactive, it is just drawn, so the alpha has to come onto the hand
    // painted pixels or a disabled row reads as "on" with nothing moved.
    const float alpha = ImGui::GetStyle().Alpha;
    // A long label cannot run under the track: it is cut with an ellipsis and
    // the full sentence hangs on the tooltip, which is the same rule every
    // other possibly-long string in the app follows.
    const std::string shown = ellipsize(label, std::max(1.0f, rowWidth - trackWidth - space(2)));
    draw->AddText(ImVec2(origin, textY),
                  ImGui::ColorConvertFloat4ToU32(ImVec4(p.textPrimary.x, p.textPrimary.y, p.textPrimary.z, alpha)),
                  shown.c_str());
    if (shown != label && hovered) {
        ImGui::SetTooltip("%s", label.c_str());
    }

    // The knob travels and the track brightens on the same tween, so the flip
    // reads as one movement. anim::value snaps on the first frame it is asked
    // for a key, so a switch appearing for the first time does not slide in.
    const float eased = anim::value("toggle." + id, value ? 1.0f : 0.0f, 18.0f);
    const ImVec2 trackMin(origin + rowWidth - trackWidth,
                          cursor.y + (rowHeight - trackHeight) * 0.5f);
    const ImVec2 trackMax(trackMin.x + trackWidth, trackMin.y + trackHeight);

    const ImVec4 trackOff(p.surfaceOverlay.x, p.surfaceOverlay.y, p.surfaceOverlay.z, 1.0f);
    const ImVec4 trackOn(p.accent.x, p.accent.y, p.accent.z, 1.0f);
    ImVec4 track = mixColor(trackOff, trackOn, eased);
    if (hovered) {
        track = mixColor(track, ImVec4(p.textPrimary.x, p.textPrimary.y, p.textPrimary.z, 1.0f), 0.10f);
    }
    track.w *= alpha;
    draw->AddRectFilled(trackMin, trackMax, ImGui::ColorConvertFloat4ToU32(track), trackRadius);

    const ImVec4 knobOff(p.textDim.x, p.textDim.y, p.textDim.z, 1.0f);
    const ImVec4 knobOn(p.background.x, p.background.y, p.background.z, 1.0f);
    const float knobX = trackMin.x + trackRadius + (trackWidth - trackHeight) * eased;
    ImVec4 knob = mixColor(knobOff, knobOn, eased);
    knob.w *= alpha;
    draw->AddCircleFilled(ImVec2(knobX, (trackMin.y + trackMax.y) * 0.5f),
                          trackRadius - trackHeight * 0.17f, ImGui::ColorConvertFloat4ToU32(knob), 16);

    ImGui::PopID();
    return changed;
}

bool delaySlider(const std::string& id, const std::string& label, int& value, int minMs, int maxMs,
                 float labelWidth, bool* ended) {
    const ThemePalette& p = zephyr::ui::activeTheme().palette;
    const ImGuiStyle& style = ImGui::GetStyle();
    // The label column is the widest label of the group, so a stack of sliders
    // shares one track start. It never takes more than 60% of the row: a card
    // narrower than its own labels must still hand the track a usable width.
    // The extra 4 px is for glyph advance rounding at fractional DPI, which
    // otherwise lets the frame's left edge sit on the label's last stroke.
    const float measured = ImGui::CalcTextSize(label.c_str()).x;
    const float column = std::min(std::max(labelWidth, measured) + style.ItemSpacing.x + 4.0f,
                                  ImGui::GetContentRegionAvail().x * 0.6f);

    ImGui::AlignTextToFramePadding();
    ImGui::PushStyleColor(ImGuiCol_Text,
                          ImVec4(p.textMuted.x, p.textMuted.y, p.textMuted.z, 1.0f));
    ImGui::TextUnformatted(label.c_str());
    ImGui::PopStyleColor();
    ImGui::SameLine(column);

    // Slider with a capped track so a manual input box fits on the same row.
    const float avail = ImGui::GetContentRegionAvail().x;
    const float trackWidth = std::max(60.0f, avail - 64.0f);
    ImGui::PushItemWidth(trackWidth);
    const std::string hidden = "##" + id;
    const bool sliderChanged = ImGui::SliderInt(hidden.c_str(), &value, minMs, maxMs, "");
    const bool sliderEnded = ImGui::IsItemDeactivatedAfterEdit();
    ImGui::PopItemWidth();

    // The readout is painted here rather than handed to SliderInt as its format
    // string: that string is printf-shaped and names one unit, and the point of
    // this widget is that the unit changes with the value mid-drag. ImGui
    // centres its own value text over the frame rect, so centring here
    // reproduces the standard look (imgui_widgets.cpp, SliderScalar).
    const ImVec2 frameMin = ImGui::GetItemRectMin();
    const ImVec2 frameMax = ImGui::GetItemRectMax();
    const std::string text = formatDelay(value > 0 ? static_cast<uint64_t>(value) : 0);
    const ImVec2 size = ImGui::CalcTextSize(text.c_str());
    const ImVec2 pos((frameMin.x + frameMax.x - size.x) * 0.5f,
                     (frameMin.y + frameMax.y - size.y) * 0.5f);
    const ImVec4 clip(frameMin.x + 2.0f, frameMin.y,
                      std::max(frameMin.x + 2.0f, frameMax.x - 2.0f), frameMax.y);
    // GetColorU32() folds in the style alpha, so BeginDisabled() dims the
    // readout exactly as it dims a stock slider's.
    ImGui::GetWindowDrawList()->AddText(ImGui::GetFont(), ImGui::GetFontSize(), pos,
                                        ImGui::GetColorU32(ImGuiCol_Text), text.c_str(), nullptr,
                                        0.0f, &clip);

    // Manual text input: type the delay directly instead of dragging the track.
    ImGui::SameLine();
    ImGui::PushItemWidth(52.0f);
    int scratch = value;
    const std::string inputId = "##ms_" + id;
    const bool inputChanged = ImGui::InputInt(inputId.c_str(), &scratch, 1, 5);
    ImGui::PopItemWidth();
    if (inputChanged) {
        value = std::clamp(scratch, minMs, maxMs);
    }
    const bool inputEnded = ImGui::IsItemDeactivatedAfterEdit();

    if (ended) {
        *ended = sliderEnded || inputEnded;
    }
    return sliderChanged || inputChanged;
}

bool reachGrid(const std::string& id, const std::vector<GridCell>& cells, int columns,
               int& selected, float cellSize) {
    if (columns <= 0 || cells.empty()) {
        return false;
    }
    // 0 means "use the token cell": space(7) is 28px at 1.0 DPI and tracks
    // the scale instead of freezing yesterday's 26px. A caller that passes a
    // positive size keeps it, so existing grids do not move.
    if (cellSize <= 0.0f) {
        cellSize = space(7);
    }
    const ThemePalette& p = zephyr::ui::activeTheme().palette;
    // A fraction of the one rounding value, the same way a badge derives its own:
    // a cell is small, and the full control radius on a square that size reads as
    // a lozenge.
    const float rounding = std::max(2.0f, activeTheme().rounding * 0.35f);
    // A quarter of the row spacing. The cells have to touch for the lit cells to
    // read as one shape, which is the whole information the grid carries.
    const float gap = std::max(1.0f, ImGui::GetStyle().ItemSpacing.x * 0.25f);
    const ImVec4 litFill(p.accent.x, p.accent.y, p.accent.z, 0.35f);
    const ImVec4 litBorder(p.accent.x, p.accent.y, p.accent.z, 0.55f);
    const ImVec4 emptyFill(p.surfaceOverlay.x, p.surfaceOverlay.y, p.surfaceOverlay.z, 1.0f);
    const ImVec4 emptyBorder(p.border.x, p.border.y, p.border.z, 1.0f);
    const ImVec4 hoverFill(p.surfaceHover.x, p.surfaceHover.y, p.surfaceHover.z, 1.0f);
    // A glyph on a filled cell has to be darker than the fill, and a glyph on an
    // empty one lighter than the frame. The accent is light in this theme, so
    // "on the fill" means the window's own background colour.
    const ImVec4 onFill(p.background.x, p.background.y, p.background.z, 1.0f);
    const ImVec4 onEmpty(p.textPrimary.x, p.textPrimary.y, p.textPrimary.z, 1.0f);
    // BeginDisabled() dims by multiplying GetStyle().Alpha; the cells are drawn
    // by hand, so the alpha has to be applied here or a disabled ring looks
    // exactly like an enabled one.
    const float alpha = ImGui::GetStyle().Alpha;

    bool clicked = false;
    ImGui::PushID(id.c_str());
    // One item for whatever follows, so a caption under the grid starts under the
    // whole grid instead of beside its last cell.
    ImGui::BeginGroup();
    for (size_t i = 0; i < cells.size(); ++i) {
        const GridCell& cell = cells[i];
        if (i % static_cast<size_t>(columns) != 0) {
            ImGui::SameLine(0.0f, gap);
        }
        ImGui::PushID(static_cast<int>(i));
        // Invisible, then drawn by hand: a real Button would paint its own frame
        // over the fill that carries the meaning.
        ImGui::InvisibleButton("##cell", ImVec2(cellSize, cellSize));
        // The rect and the hover state are read before the tooltip, which opens a
        // window of its own: everything this cell is drawn from comes off the
        // button, and reading it after another window has been opened is asking
        // for the wrong item.
        const bool hovered = ImGui::IsItemHovered();
        const ImVec2 min = ImGui::GetItemRectMin();
        const ImVec2 max = ImGui::GetItemRectMax();
        if (cell.enabled && hovered && ImGui::IsItemClicked()) {
            selected = cell.value;
            clicked = true;
        }
        if (cell.enabled && hovered && !cell.tooltip.empty()) {
            setTooltip(cell.tooltip);
        }

        ImDrawList* draw = ImGui::GetWindowDrawList();
        if (cell.lit) {
            ImVec4 fill = litFill;
            ImVec4 border = litBorder;
            fill.w *= alpha;
            border.w *= alpha;
            draw->AddRectFilled(min, max, ImGui::ColorConvertFloat4ToU32(fill), rounding);
            draw->AddRect(min, max, ImGui::ColorConvertFloat4ToU32(border), rounding);
        } else {
            ImVec4 fill = cell.enabled && hovered ? hoverFill : emptyFill;
            ImVec4 border = emptyBorder;
            fill.w *= alpha;
            border.w *= alpha;
            draw->AddRectFilled(min, max, ImGui::ColorConvertFloat4ToU32(fill), rounding);
            draw->AddRect(min, max, ImGui::ColorConvertFloat4ToU32(border), rounding);
        }
        const char* cellGlyph = cell.anchor ? icon::Bots : cell.glyph;
        if (cellGlyph != nullptr) {
            const ImVec2 glyph = ImGui::CalcTextSize(cellGlyph);
            ImVec4 glyphColor = cell.lit ? onFill : onEmpty;
            glyphColor.w *= alpha;
            draw->AddText(
                ImVec2(min.x + (cellSize - glyph.x) * 0.5f, min.y + (cellSize - glyph.y) * 0.5f),
                ImGui::ColorConvertFloat4ToU32(glyphColor), cellGlyph);
        }
        ImGui::PopID();
    }
    ImGui::EndGroup();
    ImGui::PopID();
    return clicked;
}

void setTooltip(const std::string& text) {
    if (ImGui::IsItemHovered(ImGuiHoveredFlags_DelayShort)) {
        ImGui::BeginTooltip();
        ImGui::PushTextWrapPos(ImGui::GetFontSize() * 32.0f);
        ImGui::TextUnformatted(text.c_str());
        ImGui::PopTextWrapPos();
        ImGui::EndTooltip();
    }
}

void emptyState(const std::string& title, const std::string& hint, const char* glyph,
                const char* actionLabel, std::function<void()> action) {
    // The title and the hint are sentences, and every call site writes them in
    // lowercase shorthand. Capitalising here rather than in twenty panels is
    // what keeps the two states ("no bots yet" vs "the bot is not in a world")
    // from reading like log fragments.
    const std::string heading = sentenceCase(title);
    const std::string detail = sentenceCase(hint);
    // An empty state appearing is the one moment a page has nothing to say, so
    // it is the one moment worth moving: it lifts and fades in over a fifth of
    // a second. Keyed on the title, so switching from one reason to another
    // restarts it — the two states are genuinely different events.
    static std::string shownState;
    static float progress = 1.0f;
    const std::string stateKey = heading + "\n" + detail;
    if (shownState != stateKey) {
        shownState = stateKey;
        progress = 0.0f;
    }
    progress = anim::approach(progress, 1.0f, 10.0f);
    const float eased = anim::ease(progress);
    ImGui::PushStyleVar(ImGuiStyleVar_Alpha, 0.2f + 0.8f * eased);

    const ImVec2 available = ImGui::GetContentRegionAvail();
    // The block is sized as a fraction of the space available, but never more
    // than a fixed height, so it stays centred in a short panel and does not
    // drift to the bottom of a tall one.
    const float block = std::clamp(available.y * 0.3f, 0.0f, 120.0f);
    ImGui::Dummy(ImVec2(0.0f, block * 0.5f + 6.0f * (1.0f - eased)));

    const ThemePalette& p = zephyr::ui::activeTheme().palette;
    const float width = ImGui::GetContentRegionAvail().x;
    // A faint disc behind the glyph, so the icon reads as a deliberate mark
    // rather than a stray character floating above the text.
    if (glyph == nullptr) {
        glyph = icon::Info;
    }
    {
        const ImVec2 pos = ImGui::GetCursorScreenPos();
        const float size = ImGui::GetFontSize() * 2.0f;
        const float centreX = pos.x + (width - size) * 0.5f;
        const ImVec2 centre(centreX + size * 0.5f, pos.y + size * 0.5f);
        ImGui::GetWindowDrawList()->AddCircleFilled(
            centre, size * 0.5f, ImGui::ColorConvertFloat4ToU32(ImVec4(p.textDim.x, p.textDim.y,
                                                                     p.textDim.z, 0.12f)),
            24);
        const ImVec2 textSize = ImGui::CalcTextSize(glyph);
        ImGui::GetWindowDrawList()->AddText(
            ImVec2(centreX + (size - textSize.x) * 0.5f, pos.y + (size - textSize.y) * 0.5f),
            ImGui::ColorConvertFloat4ToU32(ImVec4(p.textPrimary.x, p.textPrimary.y, p.textPrimary.z,
                                                  1.0f)),
            glyph);
        // Advance past the disc. Without this the title lands inside it, because
        // the disc is drawn at the cursor's y but only advances the layout by the
        // item spacing -- a glyph sitting on top of the words it is meant to
        // introduce.
        ImGui::Dummy(ImVec2(0.0f, size + ImGui::GetStyle().ItemSpacing.y));
    }

    ImGui::SetCursorPosX((width - ImGui::CalcTextSize(heading.c_str()).x) * 0.5f);
    coloredText(heading, StatusKind::Neutral);
    if (!detail.empty()) {
        // The hint is one step down the scale from the title. Both used to be
        // drawn at body size in the same grey, so an empty state read as two
        // lines of equal importance rather than a heading and its explanation.
        TextStyleScope caption(TextStyle::Caption);
        // The hint is wrapped and centred as a block: a line that fits is
        // centred, and a block that has to wrap is wrapped first and then
        // centred line by line. ImGui's own wrap kept the block flush with the
        // left edge, so a two-line hint in a narrow panel came out ragged.
        const float wrapWidth = std::max(120.0f, width - 24.0f);
        // Readability pass: the hint was Caption-size textMuted (#B0B0BA) on a
        // near-black page, which read as too dim next to the bright title.
        // It is now the full text token at the same Caption size, so the
        // title/hint hierarchy is carried by size, not by dimming the only
        // sentence explaining the state. The glyph takes the same step, so
        // the disc, title and hint read as one message.
        ImGui::PushStyleColor(ImGuiCol_Text, ImVec4(p.textPrimary.x, p.textPrimary.y, p.textPrimary.z,
                                                    1.0f));
        drawCentredWrapped(detail, wrapWidth);
        ImGui::PopStyleColor();
    }
    // The way out of the state, under the words that describe it. Centred with
    // the title above it, and filled rather than framed: it is the page's
    // primary action for as long as the page is empty.
    if (actionLabel != nullptr && action) {
        ImGui::Dummy(ImVec2(0.0f, space(2)));
        const float buttonWidth = std::max(120.0f, ImGui::CalcTextSize(actionLabel).x + space(6));
        ImGui::SetCursorPosX((width - buttonWidth) * 0.5f);
        // The button's own id is its label, and an empty state's action often
        // repeats a label the page already has in its toolbar ("Add proxy").
        // The scope keeps the two apart.
        ImGui::PushID("##empty_state_action");
        const bool pressed = actionButton("", actionLabel, true, nullptr, 0, buttonWidth,
                                          ButtonVariant::Primary);
        ImGui::PopID();
        if (pressed) {
            action();
        }
    }
    ImGui::PopStyleVar();
}

bool numberField(const std::string& id, const std::string& label, int& value,
                 int minValue, int maxValue, int step) {
    const ThemePalette& p = zephyr::ui::activeTheme().palette;
    const float rowHeight = ImGui::GetFrameHeight();
    const float origin = ImGui::GetCursorScreenPos().x;
    const float rowWidth = std::max(1.0f, ImGui::GetContentRegionAvail().x);

    ImGui::PushID(id.c_str());
    // The value box between the two steppers: a fixed width, so the number
    // does not shift sideways as it grows.
    const float valueWidth = 52.0f;
    const float buttonWidth = rowHeight;
    const float gap = ImGui::GetStyle().ItemSpacing.x;
    const float controlWidth = valueWidth + buttonWidth * 2.0f + gap * 2.0f;

    // The label is drawn by hand so it can share the row with the control, and
    // so it ellipsises instead of running under the steppers.
    //
    // The control sits right after the label rather than at the far edge of the
    // row: on a wide page a label on the left and a stepper on the right are
    // a sentence with a kilometre of nothing in the middle, and the two read
    // as unrelated.
    const float labelRoom = std::max(1.0f, std::min(rowWidth * 0.4f, rowWidth - controlWidth - space(2)));
    const std::string shown = ellipsize(label, labelRoom);
    const float textY = ImGui::GetCursorScreenPos().y + (rowHeight - ImGui::GetFontSize()) * 0.5f;
    ImGui::GetWindowDrawList()->AddText(
        ImVec2(origin, textY),
        ImGui::ColorConvertFloat4ToU32(ImVec4(p.textPrimary.x, p.textPrimary.y, p.textPrimary.z, 1.0f)),
        shown.c_str());

    bool changed = false;
    const float controlX = origin + ImGui::CalcTextSize(shown.c_str()).x + space(2);
    const float y = ImGui::GetCursorScreenPos().y;

    // Each of the three controls is placed by hand rather than with SameLine():
    // the label above is drawn, not an item, so SameLine would chain off an
    // unrelated item and the row would drift.
    ImGui::SetCursorScreenPos(ImVec2(controlX, y));
    ImGui::BeginDisabled(value <= minValue);
    if (ImGui::Button("-", ImVec2(buttonWidth, rowHeight))) {
        value = std::max(minValue, value - step);
        changed = true;
    }
    ImGui::EndDisabled();

    // The value itself, editable: a number a user has to nudge with two
    // buttons is a number they cannot set to 7 when they mean 7.
    ImGui::SetCursorScreenPos(ImVec2(controlX + buttonWidth + gap, y));
    ImGui::SetNextItemWidth(valueWidth);
    int edited = value;
    if (ImGui::InputInt("##value", &edited, 0, 0, ImGuiInputTextFlags_EnterReturnsTrue)) {
        edited = std::clamp(edited, minValue, maxValue);
        if (edited != value) {
            value = edited;
            changed = true;
        }
    }

    ImGui::SetCursorScreenPos(
        ImVec2(controlX + buttonWidth + gap + valueWidth + gap, y));
    ImGui::BeginDisabled(value >= maxValue);
    if (ImGui::Button("+", ImVec2(buttonWidth, rowHeight))) {
        value = std::min(maxValue, value + step);
        changed = true;
    }
    ImGui::EndDisabled();
    ImGui::PopID();
    return changed;
}

#if defined(_WIN32)
namespace {

std::wstring widen(const std::string& utf8) {
    if (utf8.empty()) {
        return {};
    }
    const int length = MultiByteToWideChar(CP_UTF8, 0, utf8.data(),
                                           static_cast<int>(utf8.size()), nullptr, 0);
    if (length <= 0) {
        return {};
    }
    std::wstring wide(static_cast<size_t>(length), L'\0');
    MultiByteToWideChar(CP_UTF8, 0, utf8.data(), static_cast<int>(utf8.size()), wide.data(),
                        length);
    return wide;
}

std::string narrow(const std::wstring& wide) {
    if (wide.empty()) {
        return {};
    }
    const int length = WideCharToMultiByte(CP_UTF8, 0, wide.data(),
                                            static_cast<int>(wide.size()), nullptr, 0, nullptr,
                                            nullptr);
    if (length <= 0) {
        return {};
    }
    std::string utf8(static_cast<size_t>(length), '\0');
    WideCharToMultiByte(CP_UTF8, 0, wide.data(), static_cast<int>(wide.size()), utf8.data(),
                        length, nullptr, nullptr);
    return utf8;
}

} // namespace
#endif

namespace {

enum class FileKind { Text, Lua, Settings };

bool pickFile(const std::string& title, std::string& outPath, FileKind kind,
              const std::string& suggestedName) {
    outPath.clear();
#if defined(_WIN32)
    const bool saving = !suggestedName.empty();
    const HRESULT initialized = CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED |
                                                            COINIT_DISABLE_OLE1DDE);
    const bool uninitialize = SUCCEEDED(initialized);
    bool picked = false;
    IFileDialog* dialog = nullptr;
    const HRESULT created = CoCreateInstance(saving ? CLSID_FileSaveDialog : CLSID_FileOpenDialog,
                                             nullptr,
                                             CLSCTX_INPROC_SERVER, IID_PPV_ARGS(&dialog));
    if (SUCCEEDED(created) && dialog != nullptr) {
        DWORD options = 0;
        if (SUCCEEDED(dialog->GetOptions(&options))) {
            dialog->SetOptions(options | FOS_FORCEFILESYSTEM | FOS_PATHMUSTEXIST |
                               (saving ? FOS_OVERWRITEPROMPT : FOS_FILEMUSTEXIST));
        }
        const COMDLG_FILTERSPEC filter = kind == FileKind::Settings
            ? COMDLG_FILTERSPEC{L"Bot settings (*.json)", L"*.json"}
            : kind == FileKind::Lua ? COMDLG_FILTERSPEC{L"Lua scripts (*.lua)", L"*.lua"}
                                   : COMDLG_FILTERSPEC{L"Text files (*.txt)", L"*.txt"};
        dialog->SetFileTypes(1, &filter);
        if (saving) {
            dialog->SetDefaultExtension(kind == FileKind::Settings ? L"json" : L"lua");
            dialog->SetFileName(widen(suggestedName).c_str());
        }
        const std::wstring wideTitle = widen(title);
        if (!wideTitle.empty()) {
            dialog->SetTitle(wideTitle.c_str());
        }
        if (SUCCEEDED(dialog->Show(nullptr))) {
            IShellItem* item = nullptr;
            if (SUCCEEDED(dialog->GetResult(&item)) && item != nullptr) {
                PWSTR path = nullptr;
                if (SUCCEEDED(item->GetDisplayName(SIGDN_FILESYSPATH, &path)) && path != nullptr) {
                    outPath = narrow(std::wstring(path));
                    picked = !outPath.empty();
                    CoTaskMemFree(path);
                }
                item->Release();
            }
        }
        dialog->Release();
    }
    if (uninitialize) {
        CoUninitialize();
    }
    return picked;
#else
    static_cast<void>(title);
    static_cast<void>(kind);
    static_cast<void>(suggestedName);
    return false;
#endif
}

} // namespace

bool pickTextFile(const std::string& title, std::string& outPath) {
    return pickFile(title, outPath, FileKind::Text, {});
}

bool pickLuaFile(const std::string& title, std::string& outPath,
                 const std::string& suggestedName) {
    return pickFile(title, outPath, FileKind::Lua, suggestedName);
}

bool pickSettingsFile(const std::string& title, std::string& outPath,
                      const std::string& suggestedName) {
    return pickFile(title, outPath, FileKind::Settings, suggestedName);
}

bool readTextFile(const std::string& utf8Path, std::string& text, std::string& error) {
    text.clear();
    error.clear();
    const std::u8string u8(reinterpret_cast<const char8_t*>(utf8Path.data()), utf8Path.size());
    const std::filesystem::path file(u8);
    std::string extension = file.extension().string();
    std::transform(extension.begin(), extension.end(), extension.begin(),
                   [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
    if (extension != ".txt") {
        error = "Only .txt files can be imported.";
        return false;
    }
    std::error_code code;
    const std::uintmax_t size = std::filesystem::file_size(file, code);
    if (code) {
        error = "Could not read " + file.filename().string() + ".";
        return false;
    }
    if (size > 8u * 1024u * 1024u) {
        error = "That file is larger than 8 MB.";
        return false;
    }
    std::ifstream input(file, std::ios::binary);
    if (!input) {
        error = "Could not open " + file.filename().string() + ".";
        return false;
    }
    text.assign(std::istreambuf_iterator<char>(input), std::istreambuf_iterator<char>());
    // A Notepad/Set-Content file may start with a UTF-8 BOM; left on the first
    // line it turns the first account's name into something with an invisible
    // prefix, which is exactly the sort of failure that reads as a parser bug.
    if (text.size() >= 3 && static_cast<unsigned char>(text[0]) == 0xEF &&
        static_cast<unsigned char>(text[1]) == 0xBB &&
        static_cast<unsigned char>(text[2]) == 0xBF) {
        text.erase(0, 3);
    }
    return true;
}

} // namespace zephyr::ui
