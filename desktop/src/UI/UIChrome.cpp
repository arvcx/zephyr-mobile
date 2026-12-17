#include "UI/UIChrome.hpp"

#include <algorithm>
#include <array>
#include <cfloat>
#include <cmath>
#include <cstring>
#include <iterator>
#include <string>

#include <imgui.h>

#include "Core/DiscordConstants.hpp"
#include "Core/Version.hpp"
#include "UI/UIAnim.hpp"
#include "UI/UIFonts.hpp"
#include "UI/UIIcons.hpp"
#include "UI/UITheme.hpp"

namespace zephyr::ui {

namespace {

const PageDescriptor kPages[] = {
    {Page::Bots, "Bots", icon::Bots, "", ""},
    {Page::List, "List", icon::List, "", "Every bot in one table, with live state."},
    {Page::Executor, "Executor", icon::Executor, "", "Lua scripts: write, run and watch them."},
    {Page::Console, "Console", icon::Console, "", "Server lines, chat and the wire."},
    {Page::World, "World", icon::World, "", "The world map and what is standing in it."},
    {Page::Proxy, "Proxy", icon::Proxy, "", "SOCKS5 proxies for the fleet, and their health."},
    {Page::Database, "Database", icon::Database, "", "The item catalogue and the game files on disk."},
    {Page::Settings, "Settings", icon::Settings, "", "Appearance, startup, licence and updates."},
};

constexpr int kPageCount = static_cast<int>(sizeof(kPages) / sizeof(kPages[0]));



ImVec4 rgba(const ImVec4& color, float alpha = 1.0f) {
    return ImVec4(color.x, color.y, color.z, alpha);
}

ImVec4 mix(const ImVec4& from, const ImVec4& to, float t) {
    return ImVec4(from.x + (to.x - from.x) * t, from.y + (to.y - from.y) * t,
                  from.z + (to.z - from.z) * t, 1.0f);
}

void hintTooltip(const char* hint) {
    if (hint != nullptr) {
        setTooltip(hint);
    }
}

/// RAII helper so the bold face is only pushed when it is actually different.
struct BoldScope {
    bool pushed = false;
    BoldScope() {
        ImFont* bold = boldFont();
        if (bold != nullptr && bold != ImGui::GetFont()) {
            ImGui::PushFont(bold);
            pushed = true;
        }
    }
    ~BoldScope() {
        if (pushed) {
            ImGui::PopFont();
        }
    }
};

/// The face a row's label is drawn in. The selected row is bold, which is a
/// second channel of state next to the marker and the colour, so a row is still
/// identifiable without either.
///
/// There is no size argument: the bold face is baked at the same size as the
/// UI face (see UIFonts), so the current font size is the size to draw both at,
/// and AddText finds the baked data already in the cache.
ImFont* rowFont(bool emphasised) {
    ImFont* bold = boldFont();
    if (emphasised && bold != nullptr) {
        return bold;
    }
    return ImGui::GetFont();
}

/// Width of "glyph + gap + label", for centring and for equal width rows.
float pairWidth(const char* glyph, const char* text, float gap) {
    return ImGui::CalcTextSize(glyph).x + gap + ImGui::CalcTextSize(text).x;
}

/// A button drawn by hand rather than by ImGui::Button, so the hover colour can
/// be eased and the press can dip. The invisible button underneath is what
/// carries hit testing and keyboard focus, so the accessibility behaviour is
/// the same as a real ImGui button.
///
/// Returns true on click. `id` names the row in the animation store.
bool motionButton(const char* id, const char* glyph, const char* text, bool enabled, ImVec2 size,
                  ButtonVariant variant) {
    const Palette p = palette();
    const ImGuiStyle& style = ImGui::GetStyle();
    // A text-only button (no glyph) has no gap in front of its label. The gap
    // is there to separate an icon from its word; with no icon it would push
    // the word off centre by half of it.
    const float gap = (glyph != nullptr && glyph[0] != '\0') ? space(2) : 0.0f;
    const ImVec2 content = ImVec2(pairWidth(glyph, text, gap) + style.FramePadding.x * 2.0f,
                                  ImGui::GetTextLineHeight() + style.FramePadding.y * 2.0f);
    if (size.x <= 0.0f) {
        size.x = content.x;
    }
    if (size.y <= 0.0f) {
        size.y = content.y;
    }

    ImGui::BeginDisabled(!enabled);
    const bool pressed = ImGui::InvisibleButton(id, size, ImGuiButtonFlags_EnableNav);
    const bool hovered = ImGui::IsItemHovered();
    const bool held = hovered && ImGui::IsMouseDown(0);
    const bool focused = ImGui::IsItemFocused();
    ImGui::EndDisabled();

    // Eased hover, so the fill arrives rather than appearing. The key is the
    // label, which is stable per button.
    const std::string key = "btn." + std::to_string(ImGui::GetID(id));
    const float hover = anim::value(key + ".h", hovered && enabled ? 1.0f : 0.0f, 16.0f);
    // The press is a short dip back towards the resting fill, which reads as
    // the button absorbing the click.
    const float dip = anim::value(key + ".d", held && enabled ? 1.0f : 0.0f, 22.0f);
    const float shade = std::max(0.0f, hover - dip * 0.55f);

    const ImVec2 min = ImGui::GetItemRectMin();
    const ImVec2 max = ImGui::GetItemRectMax();
    ImDrawList* draw = ImGui::GetWindowDrawList();
    const float rounding = style.FrameRounding;

    ImVec4 fill = mix(p.surfaceOverlay, p.surfaceHover, shade);
    ImVec4 ink = enabled ? mix(p.textSecondary, p.textPrimary, shade) : rgba(p.textMuted);
    if (variant == ButtonVariant::Primary) {
        fill = mix(p.accent, p.accentHover, shade);
        if (dip > 0.01f) {
            fill = mix(p.accentActive, p.accentHover, shade * 0.5f);
        }
        ink = rgba(p.accentInk);
        if (!enabled) {
            fill = mix(p.surfaceOverlay, p.surfaceHover, 0.4f);
            ink = rgba(p.textMuted);
        }
    } else if (variant == ButtonVariant::Destructive) {
        fill = ImVec4(p.error.x, p.error.y, p.error.z, 0.16f + 0.12f * shade);
        ink = rgba(p.error);
        if (!enabled) {
            fill = rgba(p.surfaceOverlay);
            ink = rgba(p.textDim);
        }
    } else if (variant == ButtonVariant::Quiet) {
        fill = shade > 0.01f ? rgba(p.surfaceHover, 0.6f * shade) : ImVec4(0, 0, 0, 0);
        ink = enabled ? mix(p.textMuted, p.textPrimary, shade) : rgba(p.textDim);
    }
    draw->AddRectFilled(min, max, ImGui::ColorConvertFloat4ToU32(fill), rounding);
    if (focused) {
        const ImVec4 ring = variant == ButtonVariant::Primary ? p.accentInk : p.accent;
        const float inset = space(1) * 0.5f;
        draw->AddRect(ImVec2(min.x + inset, min.y + inset), ImVec2(max.x - inset, max.y - inset),
                      ImGui::ColorConvertFloat4ToU32(rgba(ring)), std::max(0.0f, rounding - inset),
                      0, std::max(1.0f, inset * 0.75f));
    }

    const ImVec4 colour = ink;
    ImFont* font = rowFont(shade > 0.5f || variant == ButtonVariant::Primary);
    const float fontSize = ImGui::GetFontSize();
    const float textWidth = pairWidth(glyph, text, gap);
    float x = min.x + std::max(style.FramePadding.x, (max.x - min.x - textWidth) * 0.5f);
    const float baseline = min.y + (max.y - min.y - fontSize) * 0.5f;
    const ImU32 colourU32 = ImGui::ColorConvertFloat4ToU32(colour);
    draw->PushClipRect(min, max, true);
    draw->AddText(font, fontSize, ImVec2(x, baseline), colourU32, glyph);
    x += ImGui::CalcTextSize(glyph).x + gap;
    draw->AddText(font, fontSize, ImVec2(x, baseline), colourU32, text);
    draw->PopClipRect();
    return pressed;
}

} // namespace

const PageDescriptor& pageDescriptor(Page page) {
    const int index = static_cast<int>(page);
    if (index < 0 || index >= kPageCount) {
        return kPages[0];
    }
    return kPages[index];
}

Page pageFromIndex(int index) {
    if (index < 0 || index >= kPageCount) {
        return Page::Bots;
    }
    return kPages[index].page;
}

void pageHeader(Page page) {
    const PageDescriptor& descriptor = pageDescriptor(page);
    const Palette p = palette();

    {
        TextStyleScope scope(TextStyle::H1);
        ImGui::PushStyleColor(ImGuiCol_Text, rgba(p.textPrimary));
        ImGui::TextUnformatted(descriptor.label);
        ImGui::PopStyleColor();
    }
    if (descriptor.subtitle != nullptr && descriptor.subtitle[0] != '\0') {
        ImGui::SetItemTooltip("%s", descriptor.subtitle);
    }
}

bool beginHost() {
    const ImGuiViewport* viewport = ImGui::GetMainViewport();
    ImGui::SetNextWindowViewport(viewport->ID);
    ImGui::SetNextWindowPos(viewport->Pos);
    ImGui::SetNextWindowSize(viewport->Size);
    // NoDecoration drops the title bar; NoMove/NoResize/NoCollapse pin the host
    // to the viewport, so nothing can be dragged out into a floating window.
    return ImGui::Begin("##zephyr_host", nullptr,
                     ImGuiWindowFlags_NoDecoration | ImGuiWindowFlags_NoMove |
                         ImGuiWindowFlags_NoResize | ImGuiWindowFlags_NoCollapse |
                         ImGuiWindowFlags_NoSavedSettings |
                         ImGuiWindowFlags_NoBringToFrontOnFocus);

}

void endHost() { ImGui::End(); }

bool navigationTab(const char* label, const ImVec2& size, bool active) {
    const Palette p = palette();
    ImGui::PushStyleVar(ImGuiStyleVar_FrameBorderSize, 0.0f);
    ImGui::PushStyleColor(ImGuiCol_Button, active ? p.surfaceActive : rgba(p.background, 0.0f));
    ImGui::PushStyleColor(ImGuiCol_ButtonHovered, rgba(p.surfaceHover));
    ImGui::PushStyleColor(ImGuiCol_ButtonActive, rgba(p.surfaceActive));
    ImGui::PushStyleColor(ImGuiCol_Text, active ? p.textPrimary : p.textSecondary);
    const bool clicked = ImGui::Button(label, size);
    ImGui::PopStyleColor(4);
    ImGui::PopStyleVar();
    if (active) {
        const ImVec2 min = ImGui::GetItemRectMin();
        const ImVec2 max = ImGui::GetItemRectMax();
        const float inset = (max.x - min.x - std::min(space(5), (max.x - min.x) * 0.5f)) * 0.5f;
        const float line = std::max(1.0f, space(1) * 0.4f);
        ImGui::GetWindowDrawList()->AddRectFilled(
            ImVec2(min.x + inset, max.y - line),
            ImVec2(max.x - inset, max.y),
            ImGui::GetColorU32(rgba(p.accent)), line * 0.5f);
    }
    return clicked;
}

Page drawTopNavigation(Page current, Page lastTool) {
    struct NavItem {
        const char* glyph;
        const char* label;
        Page target;
        bool active;
    };
    const auto item = [&](Page page) {
        const auto& descriptor = pageDescriptor(page);
        return NavItem{descriptor.glyph, descriptor.label, page, page == current};
    };
    const std::array entries{
        item(Page::Bots), item(Page::List), item(Page::Executor), item(Page::Proxy),
        item(Page::Database),
        NavItem{icon::Wrench, "Tools", lastTool, isToolsPage(current)}, item(Page::Settings),
    };
    constexpr std::size_t tabCount = std::tuple_size_v<decltype(entries)>;

    Page selected = current;
    ImGui::PushID("top_navigation");
    ImGui::PushStyleVar(ImGuiStyleVar_ItemSpacing, ImVec2(space(1), space(1)));
    ImGui::PushStyleVar(ImGuiStyleVar_FramePadding,
                        ImVec2(ImGui::GetStyle().FramePadding.x, ImGui::GetStyle().FramePadding.y * 0.72f));

    const float available = ImGui::GetContentRegionAvail().x;
    const float gap = ImGui::GetStyle().ItemSpacing.x;
    const float equalWidth = (available - gap * (tabCount - 1)) / tabCount;
    float labelWidth = 0.0f;
    float iconLabelWidth = 0.0f;
    for (std::size_t i = 0; i < tabCount; ++i) {
        const auto& entry = entries[i];
        labelWidth = std::max(labelWidth, ImGui::CalcTextSize(entry.label).x);
        const float measured = ImGui::CalcTextSize(icon::label(entry.glyph, entry.label)).x;
        iconLabelWidth = std::max(iconLabelWidth, measured);
    }
    const bool showBoth = equalWidth >= iconLabelWidth + space(2);
    const bool showLabel = equalWidth >= labelWidth + space(2);
    const float height = std::max(ImGui::GetFrameHeight(), space(7));
    for (std::size_t i = 0; i < tabCount; ++i) {
        if (i != 0) ImGui::SameLine();
        const auto& entry = entries[i];
        const char* visible = showBoth ? icon::label(entry.glyph, entry.label)
                                      : showLabel ? entry.label : entry.glyph;
        const std::string label = std::string(visible) + "###" + entry.label;
        if (navigationTab(label.c_str(), ImVec2(equalWidth, height), entry.active)) {
            selected = entry.target;
        }
        if (!showLabel) ImGui::SetItemTooltip("%s", entry.label);
    }
    ImGui::PopStyleVar(2);
    ImGui::PopID();
    return selected;
}

bool beginContentRegion(bool fullWidth) {
    ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(fullWidth ? 0.0f : space(3), space(2)));
    const bool visible = ImGui::BeginChild("##content", ImVec2(0.0f, 0.0f),
                             ImGuiChildFlags_AlwaysUseWindowPadding,
                             ImGuiWindowFlags_NoBackground | ImGuiWindowFlags_NoScrollbar |
                                 ImGuiWindowFlags_NoScrollWithMouse);
    ImGui::PopStyleVar();
    return visible;
}

void endContentRegion() { ImGui::EndChild(); }

bool beginToolbarRow(const char* id) {
    ImGui::PushID(id);
    return ImGui::BeginChild("##toolbarrow", ImVec2(0.0f, toolbarRowHeight()),
                             ImGuiChildFlags_None);
}

void endToolbarRow() {
    ImGui::EndChild();
    ImGui::PopID();
    // EndChild already participates in ItemSpacing. A Dummy here created one
    // spacing before itself and another before the next row, so a nominal 2px
    // gap became a large empty band at high DPI. One standard gap is enough.
}

bool beginActionBar(const char* id) {
    ImGui::PushID(id);
    return ImGui::BeginChild("##actionbar", ImVec2(0.0f, actionBarHeight()),
                             ImGuiChildFlags_None);
}

float actionBarHeight() { return toolbarRowHeight() + 4.0f; }

void endActionBarRow() {
    ImGui::EndChild();
    ImGui::PopID();
    ImGui::Separator();
}

bool actionButton(const char* glyph, const char* label, bool enabled, const char* tooltip,
                  int buttonCount, float width, ButtonVariant variant) {
    // Content width by default. A caller that wants equal columns either passes
    // the button count of its row, which is what the old hard coded seventh of
    // the row was really trying to say, or computes the width itself when the
    // row has items that are not buttons -- `buttonCount` divides what is left
    // at each call, so it cannot account for a checkbox at the end of the row.
    if (width <= 0.0f && buttonCount > 0) {
        width = ImGui::GetContentRegionAvail().x / static_cast<float>(buttonCount);
    }
    const bool pressed = motionButton(label, glyph, label, enabled, ImVec2(width, 0.0f), variant);
    hintTooltip(tooltip);
    return pressed;
}

bool beginPanelPage(const char* id) { return beginPanelPage(id, ImVec2(0.0f, 0.0f)); }

bool beginPanelPage(const char* id, const ImVec2& size) {
    return beginPanelPage(id, size, ImGuiWindowFlags_None);
}

bool beginPanelPage(const char* id, const ImVec2& size, ImGuiWindowFlags flags) {
    ImGui::PushID(id);
    return ImGui::BeginChild("##page", size, ImGuiChildFlags_None,
                             flags | ImGuiWindowFlags_NoBackground);
}

void endPanelPage() {
    ImGui::EndChild();
    ImGui::PopID();
}

int sectionTabs(const char* id, int current, const char* const labels[], int count, bool fillWidth) {
    if (count <= 0) {
        return -1;
    }
    // One spacing scale for the strip: a scaled horizontal pad, a scaled gap
    // and a row height derived from the font, so two tab rows (Bots sections
    // and Bot detail) line up with each other at every DPI.
    const float padX = space(3);
    const float gap = space(1);
    const float rowHeight = ImGui::GetFontSize() + space(2);
    const float underline = std::max(1.0f, space(1) * 0.4f);
    float total = 0.0f;
    for (int i = 0; i < count; ++i) {
        total += ImGui::CalcTextSize(labels[i]).x + padX * 2.0f + gap;
    }
    if (!fillWidth && total > ImGui::GetContentRegionAvail().x - 4.0f) {
        ImGui::PushID(id);
        ImGui::SetNextItemWidth(std::min(260.0f, ImGui::GetContentRegionAvail().x));
        const int safe = std::clamp(current, 0, count - 1);
        int picked = -1;
        if (ImGui::BeginCombo("##sections_combo", labels[safe])) {
            for (int i = 0; i < count; ++i) {
                ImGui::PushID(i);
                if (ImGui::Selectable(labels[i], i == safe)) {
                    picked = i;
                }
                ImGui::PopID();
            }
            ImGui::EndCombo();
        }
        ImGui::PopID();
        return picked;
    }
    const Palette p = palette();
    const float rounding = ImGui::GetStyle().FrameRounding;
    const int safe = std::clamp(current, 0, count - 1);

    ImGui::PushID(id);
    ImGui::BeginChild("##sections", ImVec2(0.0f, rowHeight + underline),
                      ImGuiChildFlags_None,
                      ImGuiWindowFlags_NoScrollbar | ImGuiWindowFlags_NoScrollWithMouse);

    ImDrawList* draw = ImGui::GetWindowDrawList();
    const ImVec2 origin = ImGui::GetCursorScreenPos();
    const float fullLeft = origin.x;
    const float stripWidth = ImGui::GetContentRegionAvail().x;
    const float fullRight = fullLeft + stripWidth;
    const float tabGap = fillWidth ? std::min(gap, stripWidth / count * 0.1f) : gap;
    const float equalWidth = (stripWidth - tabGap * (count - 1)) / count;
    const auto tabWidth = [&](int index) {
        return fillWidth ? equalWidth : ImGui::CalcTextSize(labels[index]).x + padX * 2.0f;
    };
    const std::string key = std::string(id) + ".tab";

    draw->AddRectFilled(ImVec2(fullLeft, origin.y + rowHeight),
                        ImVec2(fullRight, origin.y + rowHeight + underline),
                        ImGui::ColorConvertFloat4ToU32(p.border));

    int pressed = -1;
    float x = fullLeft;
    for (int i = 0; i < count; ++i) {
        const bool selected = i == safe;
        const float width = tabWidth(i);
        ImGui::SetCursorScreenPos(ImVec2(x, origin.y));
        ImGui::PushID(i);
        const bool clicked =
            ImGui::InvisibleButton("##tab", ImVec2(width, rowHeight), ImGuiButtonFlags_EnableNav);
        const bool hovered = ImGui::IsItemHovered();
        const bool focused = ImGui::IsItemFocused();
        ImGui::PopID();

        const float shade =
            anim::value(key + "." + std::to_string(i) + ".h",
                        hovered && !selected ? 1.0f : 0.0f, 16.0f);
        if (selected) {
            draw->AddRectFilled(ImVec2(x, origin.y + rowHeight),
                                ImVec2(x + width, origin.y + rowHeight + underline),
                                ImGui::ColorConvertFloat4ToU32(rgba(p.accent)));
        }
        if (shade > 0.01f) {
            draw->AddRectFilled(ImVec2(x, origin.y), ImVec2(x + width, origin.y + rowHeight),
                                ImGui::ColorConvertFloat4ToU32(
                                    rgba(p.surfaceHover, 0.5f * shade)),
                                rounding);
        }
        if (focused) {
            draw->AddRect(ImVec2(x, origin.y), ImVec2(x + width, origin.y + rowHeight),
                          ImGui::ColorConvertFloat4ToU32(rgba(p.accent, 0.8f)), rounding, 0, 1.0f);
        }
        ImFont* font = rowFont(selected);
        const ImVec4 colour = selected ? p.textPrimary : mix(p.textSecondary, p.textPrimary, shade * 0.6f);
        // Every label shares one baseline, centred in the same row height.
        const float fontSize = ImGui::GetFontSize();
        const float textWidth = font->CalcTextSizeA(fontSize, FLT_MAX, 0.0f, labels[i]).x;
        const float textOffset = fillWidth ? std::max(0.0f, (width - textWidth) * 0.5f) : padX;
        const ImVec4 textClip(x, origin.y, x + width, origin.y + rowHeight);
        draw->AddText(font, fontSize,
                      ImVec2(x + textOffset, origin.y + (rowHeight - fontSize) * 0.5f),
                      ImGui::ColorConvertFloat4ToU32(colour), labels[i], nullptr, 0.0f,
                      fillWidth ? &textClip : nullptr);

        if (clicked) {
            pressed = i;
        }
        x += width + tabGap;
    }

    ImGui::EndChild();
    ImGui::PopID();
    return pressed;
}

// ---------------------------------------------------------------------------
// Content region + bottom status bar
// ---------------------------------------------------------------------------

// ---------------------------------------------------------------------------
// Settings form
// ---------------------------------------------------------------------------

void formSection(const char* title) {
    const Palette p = palette();
    ImGui::PushStyleColor(ImGuiCol_Text, rgba(p.textPrimary));
    BoldScope bold;
    ImGui::TextUnformatted(title);
    ImGui::PopStyleColor();
    const float y = ImGui::GetItemRectMax().y + space(1);
    ImGui::GetWindowDrawList()->AddLine(
        ImVec2(ImGui::GetWindowPos().x + ImGui::GetWindowContentRegionMin().x, y),
        ImVec2(ImGui::GetWindowPos().x + ImGui::GetWindowContentRegionMax().x, y),
        ImGui::GetColorU32(p.border), 1.0f);
    ImGui::Dummy(ImVec2(0.0f, space(2)));
}

void formValue(const char* label, const std::string& value, StatusKind kind) {
    const float rowWidth = ImGui::GetContentRegionAvail().x;
    const float valueColumn = std::max(rowWidth * kLabelColumnFraction,
                                      ImGui::CalcTextSize(label).x + space(3));
    const float rowStart = ImGui::GetCursorPosX();
    mutedText(label);
    if (rowWidth - valueColumn >= space(16)) {
        ImGui::SameLine(rowStart + valueColumn);
    }
    coloredText(value, kind, true);
}

} // namespace zephyr::ui
