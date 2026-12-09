#pragma once

// The theme preset selector.
//
// Six fixed presets and nothing else: the user picks one and cannot edit a
// colour, create a theme or import one (REWORKUI.md 4.4). It is a component of
// its own rather than a block inside the Settings page, because the same grid
// has to look and behave identically wherever it is drawn, and because a
// widget that only exists inside one page cannot be tested on its own.

#include "UI/UITheme.hpp"

#include <imgui.h>

namespace zephyr::ui {

/// Draws the six preset swatches and writes the picked one into `selected`.
///
/// Returns true on the frame a preset was chosen. The caller applies it and
/// persists it; the widget itself changes nothing, so the same code can be
/// driven from a test without touching the settings file.
///
/// The grid is three columns by two rows on a normal Settings card, and two
/// columns on a narrow one. Its width is capped so a wide page does not stretch
/// the swatches into colour bars.
///
/// `cellRects`, when given, receives the six cells' rectangles in preset
/// order. The caller usually does not need them; a test does, because
/// recomputing the grid's geometry in the test would be a second copy of the
/// layout, and a second copy is what drifts.
bool themePresetSelector(const char* id, ThemePreset& selected,
                         ImVec2 cellRects[6] = nullptr);

} // namespace zephyr::ui
