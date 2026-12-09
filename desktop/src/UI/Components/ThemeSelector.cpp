#include "UI/Components/ThemeSelector.hpp"

#include <algorithm>
#include <imgui.h>

#include "UI/UIWidgets.hpp"

namespace zephyr::ui {

namespace {

/// The height of the colour preview above the theme's name.
constexpr float kPreviewHeight = 22.0f;

} // namespace

bool themePresetSelector(const char* id, ThemePreset& selected, ImVec2 cellRects[6]) {
    ImGui::PushID(id);
    const auto colors = palette();

    // Three columns keeps every preset in two rows.
    // Cap very wide containers so the swatches do not become long colour bars.
    const float avail = std::min(ImGui::GetContentRegionAvail().x, space(112));
    const int columns = avail >= space(76) ? 3 : 2;
    const float gap = space(1);
    const float cellWidth = (avail - gap * static_cast<float>(columns - 1)) /
                            static_cast<float>(columns);
    bool chosen = false;

    for (int i = 0; i < kThemePresetCount; ++i) {
        if (i > 0 && i % columns != 0) {
            ImGui::SameLine(0.0f, gap);
        }
        const ThemePreset preset = static_cast<ThemePreset>(i);
        // The preview is drawn from the preset's real palette rather than from
        // a hardcoded swatch, so a preset and its preview cannot drift apart.
        const ThemePalette preview = resolveActivePalette(preset);
        const bool isSelected = preset == selected;

        // The cell's height is known before the button is made, and the button
        // has to be that tall. A zero-height invisible button would have a
        // zero-height hit area while the swatch above it was drawn 22px tall:
        // the thing the user can see would not be the thing the user can click.
        const float cellHeight =
            kPreviewHeight + ImGui::GetTextLineHeight() + space(2) + space(1);

        ImGui::PushID(static_cast<int>(preset));
        // The whole cell is one button, so the click target is the tile rather
        // than the few pixels of label text inside it.
        const bool pressed = ImGui::InvisibleButton("##theme", ImVec2(cellWidth, cellHeight),
                                                    ImGuiButtonFlags_EnableNav);
        const ImVec2 cellMin = ImGui::GetItemRectMin();
        const ImVec2 cellMax = ImGui::GetItemRectMax();
        if (cellRects != nullptr) {
            cellRects[i] = cellMin;
        }
        const bool hovered = ImGui::IsItemHovered();
        const bool focused = ImGui::IsItemFocused();

        ImDrawList* draw = ImGui::GetWindowDrawList();
        // The preview: the theme's own background, surface and accent, side by
        // side. That is the whole theme in three stripes.
        const ImVec2 swatchMin(cellMin.x + space(1), cellMin.y + space(1));
        const ImVec2 swatchMax(cellMax.x - space(1), cellMin.y + space(1) + kPreviewHeight);
        draw->AddRectFilled(swatchMin, swatchMax, ImGui::GetColorU32(preview.background), 4.0f);
        const float third = (swatchMax.x - swatchMin.x) / 3.0f;
        draw->AddRectFilled(ImVec2(swatchMin.x + third, swatchMin.y),
                            ImVec2(swatchMin.x + third * 2.0f, swatchMax.y),
                            ImGui::GetColorU32(preview.surface), 0.0f);
        draw->AddRectFilled(ImVec2(swatchMin.x + third * 2.0f, swatchMin.y), swatchMax,
                            ImGui::GetColorU32(preview.accent), 0.0f);
        // A hairline around the preview so a light theme's own background does
        // not disappear into the card.
        draw->AddRect(swatchMin, swatchMax, ImGui::GetColorU32(preview.border), 4.0f);

        // The selected state: a filled accent ring plus a checkmark. The ring
        // is the outline the PRD asks for; the checkmark is what makes the
        // state readable without relying on colour alone.
        if (isSelected) {
            draw->AddRect(cellMin, cellMax, ImGui::GetColorU32(preview.accent), 6.0f, 0, 2.0f);
            draw->AddText(ImGui::GetFont(), ImGui::GetFontSize() * 0.85f,
                          ImVec2(cellMax.x - space(3) - 9.0f, cellMin.y + space(1) + 3.0f),
                          ImGui::GetColorU32(preview.accentInk), "\xE2\x9C\x93");
        } else if (hovered || focused) {
            draw->AddRect(cellMin, cellMax,
                          ImGui::GetColorU32(focused ? colors.accent : colors.borderStrong), 6.0f, 0,
                          1.0f);
        }

        // The name under the preview, centred on the cell.
        const ImVec2 nameSize = ImGui::CalcTextSize(themePresetName(preset));
        draw->AddText(ImGui::GetFont(), ImGui::GetFontSize(),
                      ImVec2(cellMin.x + (cellWidth - nameSize.x) * 0.5f,
                             swatchMax.y + space(1)),
                      ImGui::GetColorU32(isSelected ? colors.accent : colors.textSecondary),
                      themePresetName(preset));

        if (hovered) {
            ImGui::SetTooltip("%s theme", themePresetName(preset));
        }
        if (pressed) {
            selected = preset;
            chosen = true;
        }
        ImGui::PopID();
    }

    ImGui::PopID();
    return chosen;
}

} // namespace zephyr::ui
