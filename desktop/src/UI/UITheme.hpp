#pragma once

// Zephyr visual theme system.
//
// Six preset themes: Dark, Light, Blue, Red, Purple, Green.
//
// Everything a panel draws comes from here. The palette is one struct of
// ImVec4 tokens; the six presets are six functions that fill it; applyTheme()
// pushes the result into ImGui's style. A theme switch therefore touches this
// file and nothing else.
//
// The hex comment on each token is the source of truth -- a mismatch against
// the palette is a one-line diff rather than a guess.
//
// Coloured themes (Blue, Red, Purple, Green) use dark neutral backgrounds with
// a subtle tint toward the hue. The entire interface does not become bright
// blue/red/purple/green: accents appear only on interactive elements (buttons,
// tabs, selections), never as a dominant wall colour.
//
// Design tokens: a 4px spacing grid, corner radii derived from an 8px base,
// a four-step type scale, and the control heights. See the token functions
// below.

#include <cstdint>
#include <string>

#include <imgui.h>

namespace zephyr::ui {

// ---------------------------------------------------------------------------
// Theme preset enumeration -- the six predefined themes the user can select.
// ---------------------------------------------------------------------------
enum class ThemePreset {
    Dark,
    Light,
    Blue,
    Red,
    Purple,
    Green
};

/// The number of presets, and the value an out-of-range index is clamped to.
constexpr int kThemePresetCount = 6;
constexpr ThemePreset kDefaultThemePreset = ThemePreset::Dark;

/// The preset name as the user sees it. The index is the preset's value, so
/// the Settings selector and the persistence layer cannot disagree about which
/// name belongs to which theme.
const char* themePresetName(ThemePreset preset);
/// The preset for a name, case-insensitively. Returns false for an unknown
/// name so the caller can fall back to the default rather than guess.
bool themePresetFromName(const std::string& name, ThemePreset& out);

// ---------------------------------------------------------------------------
// Per-palette tokens. Colours are ImVec4 (rgba) stored as four floats.
// ---------------------------------------------------------------------------
struct ThemePalette {
    // Surfaces -- the steps between them carry the hierarchy.
    ImVec4 background;      // main window bg
    ImVec4 surface;         // child/panel surfaces
    ImVec4 surfaceElevated; // raised panels/cards
    ImVec4 surfaceOverlay;  // frames, inputs, buttons
    ImVec4 surfaceHover;    // hover state
    ImVec4 surfaceActive;   // selected / interacting state
    ImVec4 surfaceRaised;   // a surface lifted off its parent (toast, chip)

    // Lines.
    ImVec4 border;          // general border
    ImVec4 borderStrong;    // focus ring / strong divider

    // Interaction accents -- used sparingly, never as a dominant colour.
    ImVec4 accent;          // primary action / selected
    ImVec4 accentHover;     // button / control hover
    ImVec4 accentActive;    // button pressed
    ImVec4 accentPressed;   // button pressed, deeper still
    ImVec4 accentSoft;      // accent at low alpha (selection wash, resize grip)
    /// The ink on a primary (accent-filled) button.
    ///
    /// Every preset's accent is light enough to need a dark label, and the
    /// label colour is a token rather than the background because the Light
    /// theme's background is near-white: white-on-blue is 3.7:1, and the
    /// near-black the other themes use is 5.1:1 on the same blue.
    ImVec4 accentInk;
    /// The glow colour for the active indicator and focus halos. Kept apart
    /// from `accent` because its alpha is meaningful: at full strength it
    /// would be a solid bar.
    ImVec4 glow;

    // Status hues -- meaning must not be replaced by the accent colour.
    ImVec4 success;         // positive action / good
    ImVec4 warning;         // caution
    ImVec4 error;           // destructive / failed
    ImVec4 checkOk;         // check mark / positive small indication
    ImVec4 info;            // informational text (world tile labels, etc.)

    // Live/connected state, separate from the neutral interaction accent.
    ImVec4 live;
    ImVec4 liveSoft;

    // Text hierarchy.
    ImVec4 textPrimary;     // primary text (on backgrounds)
    ImVec4 textSecondary;   // secondary text (labels, captions)
    ImVec4 textMuted;       // disabled / de-emphasised
    ImVec4 textDim;         // dimmed text (hint, placeholder)

    // Code / editor surfaces.
    ImVec4 editorBg;        // code editor background
    ImVec4 editorGutter;    // code editor gutter
    ImVec4 editorCurrentLine; // current editor line highlight
    ImVec4 editorSelection; // editor selection background
    ImVec4 editorCaret;     // editor caret cursor

    // Depth.
    ImVec4 shadow;          // surface drop shadow
};

/// The palette the panels read. This is the same type the presets fill, so a
/// theme switch is a copy rather than a conversion.
using Palette = ThemePalette;

// ---------------------------------------------------------------------------
// Full theme state -- the active preset, its palette, and the layout tokens.
// ---------------------------------------------------------------------------
struct Theme {
    /// The currently active preset -- persisted in settings and restored at
    /// launch.
    ThemePreset preset = ThemePreset::Dark;

    /// The palette for the active preset.
    ThemePalette palette;

    // Layout tokens. These live on the Theme rather than the palette because
    // they are the same for every preset: the presets change colour, not
    // geometry.
    //
    // These are designed, not ImGui's defaults. The stock 10/10/12 spacing
    // makes a tool feel like a form, because every row eats a third of its
    // height in padding. The numbers here fit a table-driven tool: enough
    // separation to scan, not enough to scroll past a dozen rows.
    float rounding = 4.0f;
    float itemSpacing = 7.0f;
    float framePadding = 7.0f;
    float windowPadding = 6.0f;
    float scrollbarSize = 9.0f;
    float fontScale = 1.0f;
    float dpiScale = 1.0f;
    bool compactRows = true;
};

// ---------------------------------------------------------------------------
// Type scale for text hierarchy.
// ---------------------------------------------------------------------------
enum class TextStyle : uint8_t {
    Caption,
    Body,
    H2,
    H1,
    Display,
};

/// Pushes the face and size for a style; pops in the destructor, so a caller
/// cannot leave a font on the stack. Bold faces are used for H1/H2 when loaded.
struct TextStyleScope {
    explicit TextStyleScope(TextStyle style);
    ~TextStyleScope();
    TextStyleScope(const TextStyleScope&) = delete;
    TextStyleScope& operator=(const TextStyleScope&) = delete;
};

// ---------------------------------------------------------------------------
// Token helpers -- layout measurements at the current DPI.
// ---------------------------------------------------------------------------
/// Pixel size for a style at the current font scale and DPI.
float textSize(TextStyle style);
float rowHeightToken();
float toolbarRowHeight();
float headerHeight();
float statusBarHeight();
/// One spacing step (4 px grid) at the current DPI.
float space(int steps);

// ---------------------------------------------------------------------------
// Theme management.
// ---------------------------------------------------------------------------
/// Apply the active theme to ImGui. Safe to call repeatedly -- the style is
/// rebuilt from the theme, so dpiScale never compounds.
void applyTheme(const Theme& theme);

/// The active theme (mutable so Settings can tweak it live).
Theme& activeTheme();

/// The active palette. Returned by value: handing out a pointer into the
/// live theme would leave the caller with a dangling reference the moment a
/// preset is applied.
Palette palette();

/// Default UI font size in pixels at 1.0 scale.
float baseFontSize();

/// Parse "#RRGGBB" into an ImGui colour (output is four floats in [0,1]).
void colorFromHex(const std::string& hex, float out[4]);

// ---------------------------------------------------------------------------
// Per-preset colour definitions.
//
// Each function returns a ThemePalette filled with the colours for the given
// preset. The background/surface values are the "base" -- coloured themes tint
// accents only, not the entire UI.
//
// The Light theme uses a very pale background so text remains legible without
// forcing a bright wall of colour. Blue/Red/Purple/Green use dark neutral
// backgrounds with a subtle tint toward the hue, so the accent colour still
// reads as an accent and not the dominant scheme.
// ---------------------------------------------------------------------------
ThemePalette darkPalette();
ThemePalette lightPalette();
ThemePalette bluePalette();
ThemePalette redPalette();
ThemePalette purplePalette();
ThemePalette greenPalette();

/// Resolve a palette for the given preset.
ThemePalette resolveActivePalette(ThemePreset preset);

/// True when every preset meets the WCAG AA minimum for normal text (4.5:1)
/// against its own background. Checked by the test suite, so a palette edit
/// that drops a theme below the minimum fails the build rather than shipping.
bool validateContrast();

} // namespace zephyr::ui
