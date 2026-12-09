#pragma once

// Font management: the UI face, the monospace face, and the icon glyphs that
// are merged into both.
//
// Faces live in assets/fonts next to the binary. When a file is missing the
// loader walks a fallback chain (system font list, then the engine default
// face) so the application still starts on a machine without the assets.

#include <string>
#include <vector>

#include <imgui.h>

namespace zephyr::ui {

/// Sizes in unscaled pixels. Everything the UI draws goes through these, so a
/// DPI or config change is one reload rather than a hunt through the panels.
struct FontMetrics {
    /// The base UI face. 13.5 rather than the previous 15.5: at a table-dense
    /// layout the old size pushed a nine column bot list off the right edge and
    /// made every row taller than it needed to be. Text stays legible because
    /// the theme keeps full contrast and the oversample is left at 3.
    float ui = 13.5f;
    float mono = 13.0f;
    /// The brand/display face: the UI face rasterised larger. Kept in the metrics
    /// so the ratio the login view asks for (title / ui) is the ratio the atlas
    /// was baked at, which is what keeps the title crisp instead of upscaled.
    float title = 22.0f;
    int oversample = 3;
};

const FontMetrics& fontMetrics();

/// Builds the atlas for the given scale. `scale` is config font scale multiplied
/// by the window DPI. Safe to call again: the previous atlas is dropped.
bool loadFonts(const std::vector<std::string>& searchRoots, float scale);

/// Registers one extra directory to probe, typically the storage root.
void addFontSearchRoot(std::string root);

/// Directories loadFonts() will probe, in order. Exposed for diagnostics.
const std::string& resolvedFontDirectory();

/// True when at least one icon range made it into the UI font atlas.
ImFont* uiFont();
ImFont* boldFont();
ImFont* titleFont();
ImFont* monoFont();
void pushMono();
void popFont();

/// "icon + label" text in the UI font, centred in the available width.
} // namespace zephyr::ui
