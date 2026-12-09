// Hallmark · redesign: native Zephyr · scope: app · palette: Zephyr presets · posture: restrained
// Critique: give navigation, the working surface and active controls distinct visual weight.
#include "UI/UITheme.hpp"

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstdlib>

#include <imgui.h>

#include "UI/UIFonts.hpp"

namespace zephyr::ui {

namespace {

Theme g_theme;
bool g_initialized = false;

/// ImGuiContext creates the style already populated with defaults; keeping a
/// copy lets a DPI change be applied by ScaleAllSizes without compounding.
///
/// The copy is per context: the test suite creates and destroys a context per
/// case, and a base style captured from a destroyed context would be a copy of
/// freed memory.
ImGuiContext* g_baseContext = nullptr;
ImGuiStyle g_baseStyle;

} // namespace

// ---------------------------------------------------------------------------
// Type scale and layout tokens
// ---------------------------------------------------------------------------

Theme& activeTheme() { return g_theme; }

Palette palette() { return g_theme.palette; }

float baseFontSize() {
    const float scale = g_theme.fontScale > 0.0f ? g_theme.fontScale : 1.0f;
    return fontMetrics().ui * scale;
}

namespace {
float effectiveScale() {
    const float dpi = g_theme.dpiScale > 0.0f ? g_theme.dpiScale : 1.0f;
    return dpi;
}
} // namespace

float textSize(TextStyle style) {
    float factor = 1.0f;
    switch (style) {
    case TextStyle::Caption: factor = 0.90f; break;
    case TextStyle::Body: factor = 1.0f; break;
    // Card and section titles are one deliberate step over body, bold. This
    // ratio is applied once now that PushFont no longer double-scales by the
    // monitor DPI: 1.06 was chosen while an H2 was silently 1.58x body, and
    // with that corrected it would be almost indistinguishable from a label.
    case TextStyle::H2: factor = 1.15f; break;
    case TextStyle::H1: factor = 1.40f; break;
    case TextStyle::Display: factor = 1.63f; break;
    }
    return baseFontSize() * effectiveScale() * factor;
}

TextStyleScope::TextStyleScope(TextStyle style) {
    const bool heading = style == TextStyle::H1 || style == TextStyle::H2 ||
                         style == TextStyle::Display;
    ImFont* font = heading && boldFont() != nullptr
                       ? boldFont()
                       : (uiFont() != nullptr ? uiFont() : ImGui::GetFont());
    // textSize() is the on-screen pixel size. PushFont() takes the *unscaled*
    // base size and ImGui multiplies it by FontScaleDpi itself, so handing it
    // textSize() applies the monitor scale twice: at 150% a 13.5px body became
    // 20.25, a 0.85 caption became 26, and an H1 became 43. That made the type
    // scale an accident of multiplication instead of the designed ratio (the
    // header title dominated every page and captions read as body text).
    const float pixels = textSize(style);
    const float dpi = ImGui::GetStyle().FontScaleDpi;
    ImGui::PushFont(font, dpi > 0.0f ? pixels / dpi : pixels);
}

TextStyleScope::~TextStyleScope() { ImGui::PopFont(); }

float space(int steps) { return 4.0f * static_cast<float>(steps) * effectiveScale(); }
float rowHeightToken() { return 30.0f * effectiveScale(); }
float toolbarRowHeight() {
    // Dense command rows should clear the current frame without becoming a
    // second header. At 150% DPI the old 34px token became 51px around a ~30px
    // control, leaving more empty space than control in stacked toolbars.
    return std::max(30.0f * effectiveScale(), baseFontSize() + 12.0f * effectiveScale());
}
float headerHeight() {
    // Sized for the H1 it actually holds. It was 38 logical px while the title
    // was accidentally 43 physical px tall on a 150% display, so the row only
    // looked right because the title overflowed it.
    return std::max(32.0f * effectiveScale(), baseFontSize() + 12.0f * effectiveScale());
}
float statusBarHeight() { return 26.0f * effectiveScale(); }

void colorFromHex(const std::string& hex, float out[4]) {
    unsigned int value = 0;
    std::string text = hex;
    if (!text.empty() && text[0] == '#') {
        text = text.substr(1);
    }
    if (text.size() >= 6) {
        value = static_cast<unsigned int>(std::strtoul(text.substr(0, 6).c_str(), nullptr, 16));
    }
    out[0] = static_cast<float>((value >> 16) & 0xFF) / 255.0f;
    out[1] = static_cast<float>((value >> 8) & 0xFF) / 255.0f;
    out[2] = static_cast<float>(value & 0xFF) / 255.0f;
    out[3] = 1.0f;
}

// ---------------------------------------------------------------------------
// Preset names -- the index is the value, so the Settings selector and the
// persistence layer cannot disagree about which name belongs to which theme.
// ---------------------------------------------------------------------------

const char* themePresetName(ThemePreset preset) {
    switch (preset) {
    case ThemePreset::Dark: return "Dark";
    case ThemePreset::Light: return "Light";
    case ThemePreset::Blue: return "Blue";
    case ThemePreset::Red: return "Red";
    case ThemePreset::Purple: return "Purple";
    case ThemePreset::Green: return "Green";
    }
    return "Dark";
}

bool themePresetFromName(const std::string& name, ThemePreset& out) {
    std::string lowered;
    lowered.reserve(name.size());
    for (const char c : name) {
        lowered.push_back(static_cast<char>(std::tolower(static_cast<unsigned char>(c))));
    }
    for (int i = 0; i < kThemePresetCount; ++i) {
        const ThemePreset preset = static_cast<ThemePreset>(i);
        // Both sides are lowercased: the preset names are written with a
        // capital, and a hand-edited settings file need not be.
        std::string candidate = themePresetName(preset);
        for (char& c : candidate) {
            c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
        }
        if (lowered == candidate) {
            out = preset;
            return true;
        }
    }
    return false;
}

// ---------------------------------------------------------------------------
// Per-preset palette definitions.
//
// Each function returns a ThemePalette with the colours for the given preset.
// Colours are sourced from the REWORKUI.md token specifications.
// ---------------------------------------------------------------------------

namespace {

/// A colour from a hex string, so the palettes read as the tokens they are
/// rather than as four opaque decimals. The hex is the source of truth: the
/// comment on each line is the token, and the value is derived from it.
ImVec4 hex(const char* value, float alpha = 1.0f) {
    float out[4] = {0.0f, 0.0f, 0.0f, 1.0f};
    colorFromHex(value, out);
    out[3] = alpha;
    return ImVec4(out[0], out[1], out[2], out[3]);
}

/// The layout tokens every preset shares. They are set on the Theme, not on
/// the palette, but a palette is also handed to applyTheme() directly by the
/// theme switcher, so the tokens are filled here too.
ThemePalette withSharedTokens(ThemePalette p) {
    // The glow is a highlight on the focus ring and the active indicator, so it
    // is the text colour rather than white: a white glow is invisible on the
    // Light theme's near-white surfaces and reads as a blue haze on the
    // coloured ones.
    p.glow = hex("#FFFFFF", 0.16f);
    if (p.textPrimary.x + p.textPrimary.y + p.textPrimary.z < 1.5f) {
        // A light theme's primary text is dark, so its glow is dark too.
        p.glow = ImVec4(p.textPrimary.x, p.textPrimary.y, p.textPrimary.z, 0.16f);
    }
    return p;
}

} // namespace

// --- Dark theme (baseline / compact navy) ---
ThemePalette darkPalette() {
    ThemePalette p;
    // Navy surfaces with restrained blue controls, inspired by the compact
    // operator UI reference while retaining Zephyr's own layout and labels.
    p.background = hex("#03111B");
    p.surface = hex("#041927");
    p.surfaceElevated = hex("#062238");
    p.surfaceOverlay = hex("#071D2C");
    p.surfaceHover = hex("#0A2D42");
    p.surfaceActive = hex("#0A2D42");
    p.surfaceRaised = hex("#041A28");

    // Lines.
    p.border = hex("#0A3850");
    p.borderStrong = hex("#5D91AA", 0.65f);

    // Blue for focus and primary actions.
    p.accent = hex("#0878B8");
    p.accentHover = hex("#128BCB");
    p.accentActive = hex("#066AA3");
    p.accentPressed = hex("#075C8B");
    p.accentSoft = hex("#0878B8", 0.20f);
    p.accentInk = hex("#FFFFFF");

    // Status hues -- meaning carriers, not replaced by accent.
    p.success = hex("#62CFA0");
    p.warning = hex("#E8BE74");
    p.error = hex("#FF8790");
    p.checkOk = hex("#62CFA0");
    p.info = hex("#A9C5D4");

    // Live / connected state.
    p.live = hex("#62CFA0");
    p.liveSoft = hex("#62CFA0", 0.20f);

    // Text hierarchy.
    p.textPrimary = hex("#F2F3F5");
    p.textSecondary = hex("#C1D0D8");
    p.textMuted = hex("#98AFBC");
    p.textDim = hex("#7893A2");

    // Code surfaces.
    p.editorBg = hex("#020D15");
    p.editorGutter = hex("#7893A2");
    p.editorCurrentLine = hex("#0B2535");
    p.editorSelection = hex("#0878B8", 0.28f);
    p.editorCaret = hex("#F2F3F5");

    // Depth.
    p.shadow = hex("#000000", 0.35f);

    return withSharedTokens(p);
}

// --- Light theme (pale, high contrast) ---
ThemePalette lightPalette() {
    ThemePalette p;
    // Slate canvas, with off-white cards and separate input fills. The
    // specification's anchors: background #F5F5F7, surface #FFFFFF, accent
    // #3B82F6.
    p.background = hex("#F5F5F7");
    p.surface = hex("#FFFFFF");
    p.surfaceElevated = hex("#FFFFFF");
    p.surfaceOverlay = hex("#EBEDF2");
    p.surfaceHover = hex("#E2E5EC");
    p.surfaceActive = hex("#D4D8E2");
    p.surfaceRaised = hex("#FAFAFC");

    // Lines.
    p.border = hex("#D7DAE2");
    p.borderStrong = hex("#6B7488", 0.60f);

    // Accents -- blue is the only hue allowed as a primary accent.
    p.accent = hex("#3B82F6");
    p.accentHover = hex("#5A95F8");
    p.accentActive = hex("#2F73E6");
    p.accentPressed = hex("#2865D2");
    p.accentSoft = hex("#3B82F6", 0.16f);
    // Near-black, not white: white on this blue is 3.4:1 and the ink on a
    // filled button has to clear 4.5:1.
    p.accentInk = hex("#0B1020");

    // Status hues -- kept distinct so they remain meaningful. The success is
    // the dark green rather than the mid one: a mid green on a white surface
    // is 3.4:1, and this is text as often as it is a dot.
    p.success = hex("#067A55");
    p.warning = hex("#A04412");
    p.error = hex("#B62545");
    p.checkOk = hex("#15803D");
    p.info = hex("#3A5B84");

    // Live / connected state.
    p.live = hex("#067A55");
    p.liveSoft = hex("#067A55", 0.20f);

    // Text hierarchy -- dark on pale so contrast is high.
    p.textPrimary = hex("#15181D");
    p.textSecondary = hex("#4A5260");
    p.textMuted = hex("#6E7583");
    p.textDim = hex("#8A909C");

    // Code surfaces -- a dark editor on a light UI reads as a code well.
    p.editorBg = hex("#1B1B1E");
    p.editorGutter = hex("#A0A0AA");
    p.editorCurrentLine = hex("#2C2C32");
    p.editorSelection = hex("#3B82F6", 0.25f);
    p.editorCaret = hex("#F0F0F4");

    // Depth -- subtle on a light background.
    p.shadow = hex("#000000", 0.12f);

    return withSharedTokens(p);
}

// --- Blue theme (dark neutral + blue accent) ---
ThemePalette bluePalette() {
    ThemePalette p;
    // Surfaces -- dark neutral, slightly cooler than pure graphite. The
    // specification's anchors: background #0B101A, surface #141D2B, accent
    // #4B91FF.
    p.background = hex("#0B101A");
    p.surface = hex("#141D2B");
    p.surfaceElevated = hex("#1A2536");
    p.surfaceOverlay = hex("#212E43");
    p.surfaceHover = hex("#2A3950");
    p.surfaceActive = hex("#34455F");
    p.surfaceRaised = hex("#182233");

    // Lines.
    p.border = hex("#27364C");
    p.borderStrong = hex("#7E93B4", 0.55f);

    // Accent -- blue, used sparingly on buttons/tabs.
    p.accent = hex("#4B91FF");
    p.accentHover = hex("#6BA3FF");
    p.accentActive = hex("#3D82EE");
    p.accentPressed = hex("#3172D8");
    p.accentSoft = hex("#4B91FF", 0.20f);
    p.accentInk = hex("#0A1220");

    // Status hues -- kept distinct.
    p.success = hex("#62CFA0");
    p.warning = hex("#E8BE74");
    p.error = hex("#FF8790");
    p.checkOk = hex("#62CFA0");
    p.info = hex("#A3B2C8");

    // Live / connected state.
    p.live = hex("#62CFA0");
    p.liveSoft = hex("#62CFA0", 0.20f);

    // Text hierarchy -- light on dark neutral.
    p.textPrimary = hex("#EEF2F8");
    p.textSecondary = hex("#B6C1D3");
    p.textMuted = hex("#8D9AB0");
    p.textDim = hex("#6E7B91");

    // Code surfaces.
    p.editorBg = hex("#0D141F");
    p.editorGutter = hex("#7E8AA0");
    p.editorCurrentLine = hex("#1A2536");
    p.editorSelection = hex("#4B91FF", 0.28f);
    p.editorCaret = hex("#E9EEF6");

    // Depth.
    p.shadow = hex("#000000", 0.40f);

    return withSharedTokens(p);
}

// --- Red theme (dark neutral + red accent) ---
ThemePalette redPalette() {
    ThemePalette p;
    // Surfaces -- noir black through maroon. The specification's anchors:
    // background #160E12, surface #21171C, accent #F06470.
    p.background = hex("#160E12");
    p.surface = hex("#21171C");
    p.surfaceElevated = hex("#2B1F24");
    p.surfaceOverlay = hex("#33262B");
    p.surfaceHover = hex("#3E2E33");
    p.surfaceActive = hex("#4B373C");
    p.surfaceRaised = hex("#251B1F");

    // Lines.
    p.border = hex("#3B2A30");
    p.borderStrong = hex("#A57882", 0.55f);

    // Accent -- red, used sparingly on buttons/tabs.
    p.accent = hex("#F06470");
    p.accentHover = hex("#F57F89");
    p.accentActive = hex("#E25764");
    p.accentPressed = hex("#CE4955");
    p.accentSoft = hex("#F06470", 0.20f);
    p.accentInk = hex("#1A0D10");

    // Status hues -- kept distinct. The error is a lighter rose than the
    // accent so a destructive action never reads as the theme's own colour.
    p.success = hex("#62CFA0");
    p.warning = hex("#E8BE74");
    p.error = hex("#FF8790");
    p.checkOk = hex("#62CFA0");
    p.info = hex("#C7AEB4");

    // Live / connected state.
    p.live = hex("#62CFA0");
    p.liveSoft = hex("#62CFA0", 0.20f);

    // Text hierarchy -- light on dark neutral.
    p.textPrimary = hex("#F0E9EA");
    p.textSecondary = hex("#CDBABC");
    p.textMuted = hex("#A89094");
    p.textDim = hex("#876F73");

    // Code surfaces.
    p.editorBg = hex("#1B1215");
    p.editorGutter = hex("#9A8689");
    p.editorCurrentLine = hex("#2B1F24");
    p.editorSelection = hex("#F06470", 0.28f);
    p.editorCaret = hex("#F0E9EA");

    // Depth.
    p.shadow = hex("#000000", 0.40f);

    return withSharedTokens(p);
}

// --- Purple theme (dark neutral + purple accent) ---
ThemePalette purplePalette() {
    ThemePalette p;
    // Surfaces -- charcoal indigo through slate violet. The specification's
    // anchors: background #110F1A, surface #1B1728, accent #A78BFA.
    p.background = hex("#110F1A");
    p.surface = hex("#1B1728");
    p.surfaceElevated = hex("#232037");
    p.surfaceOverlay = hex("#2A2642");
    p.surfaceHover = hex("#332F4F");
    p.surfaceActive = hex("#3D395D");
    p.surfaceRaised = hex("#1E1A2D");

    // Lines.
    p.border = hex("#322C4A");
    p.borderStrong = hex("#8C85B0", 0.55f);

    // Accent -- lavender for buttons and tabs. This is the one colour that
    // makes the theme purple at all: it was a near-white silver before, which
    // left a theme named Purple with no purple on screen.
    p.accent = hex("#A78BFA");
    p.accentHover = hex("#BCA2FC");
    p.accentActive = hex("#9578F0");
    p.accentPressed = hex("#8065DA");
    p.accentSoft = hex("#A78BFA", 0.20f);
    p.accentInk = hex("#141024");

    // Status hues -- kept distinct.
    p.success = hex("#62CFA0");
    p.warning = hex("#E8BE74");
    p.error = hex("#FF8790");
    p.checkOk = hex("#62CFA0");
    p.info = hex("#BDB4D4");

    // Live / connected state.
    p.live = hex("#62CFA0");
    p.liveSoft = hex("#62CFA0", 0.20f);

    // Text hierarchy -- light on dark neutral.
    p.textPrimary = hex("#EFEDF8");
    p.textSecondary = hex("#C6C1DC");
    p.textMuted = hex("#9E98B8");
    p.textDim = hex("#7F7999");

    // Code surfaces.
    p.editorBg = hex("#151122");
    p.editorGutter = hex("#8B85A4");
    p.editorCurrentLine = hex("#232037");
    p.editorSelection = hex("#A78BFA", 0.28f);
    p.editorCaret = hex("#EFEDF8");

    // Depth.
    p.shadow = hex("#000000", 0.40f);

    return withSharedTokens(p);
}

// --- Green theme (dark neutral + green accent) ---
ThemePalette greenPalette() {
    ThemePalette p;
    // Surfaces -- dark neutral with a green cast. The specification's
    // anchors: background #0D1511, surface #16211B, accent #55C68A.
    p.background = hex("#0D1511");
    p.surface = hex("#16211B");
    p.surfaceElevated = hex("#1C2A22");
    p.surfaceOverlay = hex("#223129");
    p.surfaceHover = hex("#2A3B32");
    p.surfaceActive = hex("#33473C");
    p.surfaceRaised = hex("#18251D");

    // Lines.
    p.border = hex("#25382C");
    p.borderStrong = hex("#7FA48D", 0.55f);

    // Accent -- green, used sparingly on buttons/tabs.
    p.accent = hex("#55C68A");
    p.accentHover = hex("#6FD49A");
    p.accentActive = hex("#48B47D");
    p.accentPressed = hex("#3CA26E");
    p.accentSoft = hex("#55C68A", 0.20f);
    p.accentInk = hex("#08160E");

    // Status hues -- kept distinct.
    p.success = hex("#62CFA0");
    p.warning = hex("#E8BE74");
    p.error = hex("#FF8790");
    p.checkOk = hex("#62CFA0");
    p.info = hex("#A3B5A8");

    // Live / connected state.
    p.live = hex("#62CFA0");
    p.liveSoft = hex("#62CFA0", 0.20f);

    // Text hierarchy -- light on dark neutral.
    p.textPrimary = hex("#EDF4EF");
    p.textSecondary = hex("#BCCBC1");
    p.textMuted = hex("#94A69A");
    p.textDim = hex("#74877B");

    // Code surfaces.
    p.editorBg = hex("#0F1A14");
    p.editorGutter = hex("#7E9084");
    p.editorCurrentLine = hex("#1C2A22");
    p.editorSelection = hex("#55C68A", 0.28f);
    p.editorCaret = hex("#EDF4EF");

    // Depth.
    p.shadow = hex("#000000", 0.40f);

    return withSharedTokens(p);
}

ThemePalette resolveActivePalette(ThemePreset preset) {
    switch (preset) {
    case ThemePreset::Dark: return darkPalette();
    case ThemePreset::Light: return lightPalette();
    case ThemePreset::Blue: return bluePalette();
    case ThemePreset::Red: return redPalette();
    case ThemePreset::Purple: return purplePalette();
    case ThemePreset::Green: return greenPalette();
    }
    return darkPalette();
}

// ---------------------------------------------------------------------------
// WCAG AA contrast validation
// ---------------------------------------------------------------------------

namespace {

/// The relative luminance of a colour, per WCAG 2.1. The sRGB channels are
/// linearised first: a gamma-encoded channel is not proportional to the light
/// it carries, and skipping that step is what makes a "contrast check" agree
/// with nothing.
float relativeLuminance(const ImVec4& color) {
    const auto channel = [](float value) {
        const float v = std::clamp(value, 0.0f, 1.0f);
        return v <= 0.04045f ? v / 12.92f : std::pow((v + 0.055f) / 1.055f, 2.4f);
    };
    const float r = channel(color.x);
    const float g = channel(color.y);
    const float b = channel(color.z);
    return 0.2126f * r + 0.7152f * g + 0.0722f * b;
}

/// The WCAG contrast ratio between two colours, from 1.0 to 21.0.
float contrastRatio(const ImVec4& a, const ImVec4& b) {
    const float la = relativeLuminance(a);
    const float lb = relativeLuminance(b);
    const float lighter = std::max(la, lb);
    const float darker = std::min(la, lb);
    return (lighter + 0.05f) / (darker + 0.05f);
}

/// WCAG AA for normal text.
constexpr float kAaNormalText = 4.5f;
/// WCAG AA for large text (18pt, or 14pt bold) and for UI components.
constexpr float kAaLargeText = 3.0f;

} // namespace

bool validateContrast() {
    for (int i = 0; i < kThemePresetCount; ++i) {
        const ThemePreset preset = static_cast<ThemePreset>(i);
        const ThemePalette p = resolveActivePalette(preset);
        // Primary text on the window background: the text every panel shows.
        if (contrastRatio(p.textPrimary, p.background) < kAaNormalText) {
            return false;
        }
        // Secondary text: captions and labels. These are the ones that fail
        // first when a palette is darkened, so they are checked explicitly.
        if (contrastRatio(p.textSecondary, p.background) < kAaNormalText) {
            return false;
        }
        // Muted text is disabled text, which WCAG exempts, but a floor of 3:1
        // keeps it readable rather than merely present.
        if (contrastRatio(p.textMuted, p.background) < kAaLargeText) {
            return false;
        }
        // The label on a primary button: the accent is the fill and accentInk
        // is the label. This is the check that catches a light theme whose
        // near-white background would otherwise be the ink -- 3.4:1 on the
        // Light accent, where the near-black ink is 5.1:1 on the same blue.
        if (contrastRatio(p.accentInk, p.accent) < kAaNormalText) {
            return false;
        }
        // The accent itself on the background: it is used for a selected
        // tab's label and for a focus ring, so it has to be visible.
        if (contrastRatio(p.accent, p.background) < kAaLargeText) {
            return false;
        }
        // The status hues must be readable on the surface they sit on.
        if (contrastRatio(p.success, p.surface) < kAaNormalText ||
            contrastRatio(p.warning, p.surface) < kAaNormalText ||
            contrastRatio(p.error, p.surface) < kAaNormalText) {
            return false;
        }
    }
    return true;
}

// ---------------------------------------------------------------------------
// Theme application to ImGui
// ---------------------------------------------------------------------------

void applyTheme(const Theme& theme) {
    g_theme = theme;
    // The palette is resolved from the preset rather than trusted from the
    // caller: a preset is the only source of truth for a theme's colours, and
    // a stale palette left behind by a previous switch would show the old
    // theme's colours with the new theme's metrics.
    g_theme.palette = resolveActivePalette(theme.preset);

    if (!g_initialized || g_baseContext != ImGui::GetCurrentContext()) {
        ImGui::StyleColorsDark();
        g_baseStyle = ImGui::GetStyle();
        g_initialized = true;
        g_baseContext = ImGui::GetCurrentContext();
    }

    ImGuiStyle& style = g_baseStyle;
    const ThemePalette& p = g_theme.palette;

    auto set = [&](ImGuiCol index, const ImVec4& color) {
        style.Colors[index] = color;
    };
    auto setAlpha = [&](ImGuiCol index, const ImVec4& color, float alpha) {
        style.Colors[index] = ImVec4(color.x, color.y, color.z, alpha);
    };

    // Surfaces
    set(ImGuiCol_WindowBg, p.background);
    set(ImGuiCol_ChildBg, p.surface);
    set(ImGuiCol_PopupBg, p.surfaceElevated);
    set(ImGuiCol_Border, p.border);
    // Was background at alpha 0 (fully off). A flat monochrome UI with no
    // shadow anywhere reads as a stack of paper cutouts: a card, a popup and
    // the window behind it all sit at the same visual depth with only a 1px
    // border to say otherwise. This is deliberately subtle -- see
    // ThemePalette::shadow -- so it reads as depth, not as a new line colour.
    set(ImGuiCol_BorderShadow, p.shadow);

    // Text
    set(ImGuiCol_Text, p.textPrimary);
    // Disabled text is a label the user cannot act on yet, not invisible text:
    // the dim colour on a dark surface was dark enough that a disabled
    // full-width button read as empty, which is why "Create bot" looked like
    // it had lost its icon and label. Blended toward the normal text colour
    // so the words and the glyph stay legible while still reading as off.
    {
        float disabled[4] = {p.textMuted.x, p.textMuted.y, p.textMuted.z, p.textMuted.w};
        disabled[0] += (p.textPrimary.x - disabled[0]) * 0.45f;
        disabled[1] += (p.textPrimary.y - disabled[1]) * 0.45f;
        disabled[2] += (p.textPrimary.z - disabled[2]) * 0.45f;
        set(ImGuiCol_TextDisabled, ImVec4(disabled[0], disabled[1], disabled[2], p.textMuted.w));
    }

    // Frames (inputs)
    set(ImGuiCol_FrameBg, p.surfaceElevated);
    set(ImGuiCol_FrameBgHovered, p.surfaceHover);
    set(ImGuiCol_FrameBgActive, p.surfaceActive);

    // Title / menu / scrollbar
    set(ImGuiCol_TitleBg, p.background);
    set(ImGuiCol_TitleBgActive, p.background);
    set(ImGuiCol_TitleBgCollapsed, p.background);
    set(ImGuiCol_MenuBarBg, p.surface);
    setAlpha(ImGuiCol_ScrollbarBg, p.background, 0.0f);
    set(ImGuiCol_ScrollbarGrab, p.borderStrong);
    setAlpha(ImGuiCol_ScrollbarGrabHovered, p.textMuted, 0.68f);
    setAlpha(ImGuiCol_ScrollbarGrabActive, p.accent, 0.55f);

    // Accent
    set(ImGuiCol_CheckMark, p.checkOk);
    set(ImGuiCol_SliderGrab, p.accent);
    set(ImGuiCol_SliderGrabActive, p.accentHover);
    set(ImGuiCol_Separator, p.border);
    set(ImGuiCol_SeparatorHovered, p.borderStrong);
    set(ImGuiCol_SeparatorActive, p.accent);

    // Buttons and headers: flat, no gradient, hover lifts one step.
    set(ImGuiCol_Button, p.surfaceOverlay);
    set(ImGuiCol_ButtonHovered, p.surfaceHover);
    set(ImGuiCol_ButtonActive, p.surfaceActive);
    set(ImGuiCol_Header, p.surfaceOverlay);
    set(ImGuiCol_HeaderHovered, p.surfaceHover);
    set(ImGuiCol_HeaderActive, p.surfaceActive);

    // Tabs share the button colours; the bar itself recedes into the background.
    set(ImGuiCol_Tab, p.surface);
    set(ImGuiCol_TabHovered, p.surfaceHover);
    set(ImGuiCol_TabSelected, p.surfaceActive);
    set(ImGuiCol_TabSelectedOverline, p.accent);
    set(ImGuiCol_TabDimmed, p.background);
    set(ImGuiCol_TabDimmedSelected, p.surfaceHover);

    set(ImGuiCol_PlotLines, p.border);
    set(ImGuiCol_PlotLinesHovered, p.accent);
    set(ImGuiCol_PlotHistogram, p.accent);
    set(ImGuiCol_PlotHistogramHovered, p.accentHover);

    set(ImGuiCol_TableHeaderBg, p.surfaceElevated);
    setAlpha(ImGuiCol_TableBorderStrong, p.border, 0.0f);
    setAlpha(ImGuiCol_TableBorderLight, p.border, 0.72f);
    setAlpha(ImGuiCol_TableRowBg, p.surface, 0.0f);
    setAlpha(ImGuiCol_TableRowBgAlt, p.surface, 0.62f);

    setAlpha(ImGuiCol_TextSelectedBg, p.accent, 0.35f);
    set(ImGuiCol_DockingPreview, p.accentSoft);
    set(ImGuiCol_DockingEmptyBg, p.background);
    set(ImGuiCol_NavCursor, p.accent);
    set(ImGuiCol_NavWindowingHighlight, p.accent);
    setAlpha(ImGuiCol_NavWindowingDimBg, p.background, 0.6f);
    if (theme.preset == ThemePreset::Light) {
        set(ImGuiCol_ModalWindowDimBg, hex("#263248", 0.32f));
    } else {
        setAlpha(ImGuiCol_ModalWindowDimBg, p.background, 0.75f);
    }
    set(ImGuiCol_ResizeGrip, p.accentSoft);
    set(ImGuiCol_ResizeGripHovered, p.accent);
    set(ImGuiCol_ResizeGripActive, p.accent);

    // Colours ImGui 1.93 added. Left unset they fall back to the stock style's
    // blue, which is the one thing that makes a themed tool look unthemed.
    // Note there is no ImGuiCol_TextLinkHovered in this tree: only TextLink.
    set(ImGuiCol_TextLink, p.accent);
    set(ImGuiCol_UnsavedMarker, p.warning);
    set(ImGuiCol_TabActive, p.surfaceActive);
    set(ImGuiCol_TabUnfocused, p.background);
    set(ImGuiCol_TabUnfocusedActive, p.surfaceActive);
    set(ImGuiCol_TabDimmedSelectedOverline, p.borderStrong);
    setAlpha(ImGuiCol_CheckboxSelectedBg, p.accent, 0.35f);
    setAlpha(ImGuiCol_InputTextCursor, p.accent, 0.85f);
    set(ImGuiCol_DragDropTarget, p.accent);
    set(ImGuiCol_DragDropTargetBg, p.accentSoft);
    set(ImGuiCol_TreeLines, p.border);
    setAlpha(ImGuiCol_NavHighlight, p.accent, 0.45f);

    // Metrics
    style.WindowRounding = theme.rounding + 1.0f;
    style.ChildRounding = theme.rounding;
    // One step rounder than a card. A popup/combo/context-menu is a floating
    // element, not a structural container the way a card is, and sharing the
    // card's exact radius was making the command palette and every dropdown
    // read as "another card" instead of something that floats above the page.
    style.PopupRounding = theme.rounding + 2.0f;
    // Compact controls use tighter corners than the panels around them.
    style.FrameRounding = std::clamp(theme.rounding - 2.0f, 0.0f, 6.0f);
    style.ScrollbarRounding = theme.rounding + 1.0f;
    style.GrabRounding = theme.rounding - 1.0f;
    style.TabRounding = style.FrameRounding;
    style.MenuItemRounding = theme.rounding - 1.0f;

    // Compact rows tightens the vertical rhythm only. Widths are left alone so
    // a table's columns keep their content sized, and the font is untouched so
    // text stays legible: this is about fitting more rows on screen, not
    // shrinking the text. The flag used to be read from the config and then
    // never used, so the checkbox did nothing; it works now.
    // Keep compact mode dense enough for tables, but not so tight that a new
    // user has difficulty identifying the row or clicking a control.
    const float rowScale = theme.compactRows ? 0.68f : 1.0f;
    const float spacing = theme.itemSpacing * rowScale;
    const float frame = theme.framePadding * rowScale;

    style.WindowPadding = ImVec2(theme.windowPadding, theme.windowPadding * rowScale);
    style.FramePadding = ImVec2(frame, frame * 0.6f);
    style.ItemSpacing = ImVec2(spacing, spacing * 0.9f);
    style.ItemInnerSpacing = ImVec2(spacing * 0.6f, spacing * 0.5f);
    style.CellPadding = ImVec2(spacing * 0.6f, frame * 0.5f);
    style.ScrollbarSize = theme.scrollbarSize * rowScale;
    style.ScrollbarPadding = 2.0f;
    style.GrabMinSize = 10.0f;
    style.TabMinWidthBase = 24.0f;
    style.TabMinWidthShrink = 12.0f;
    style.TabCloseButtonMinWidthSelected = 16.0f;
    style.TabCloseButtonMinWidthUnselected = 0.0f;
    style.IndentSpacing = 18.0f;
    style.ColumnsMinSpacing = theme.itemSpacing + 2.0f;
    style.WindowBorderSize = 0.0f;
    style.ChildBorderSize = 1.0f;
    style.PopupBorderSize = 1.0f;
    style.FrameBorderSize = 1.0f;
    style.TabBarBorderSize = 1.0f;
    style.TabBarOverlineSize = 2.0f;
    style.SeparatorSize = 1.0f;
    style.SeparatorTextBorderSize = 1.0f;
    style.SeparatorTextPadding = ImVec2(theme.itemSpacing, theme.framePadding * 0.4f);
    style.DockingSeparatorSize = 1.0f;
    style.DragDropTargetBorderSize = 1.0f;
    style.InputTextCursorSize = 1.0f;
    style.WindowMenuButtonPosition = ImGuiDir_None;
    style.MouseCursorScale = 1.0f;
    style.AntiAliasedLines = true;
    style.AntiAliasedLinesUseTex = true;
    style.AntiAliasedFill = true;
    style.CircleTessellationMaxError = 0.18f;
    style.CurveTessellationMaxError = 1.25f;
    style.DisabledAlpha = 0.5f;

    style.FontSizeBase = baseFontSize();

    ImGui::GetStyle() = g_baseStyle;
    // ScaleAllSizes covers padding, rounding and thickness but explicitly does
    // not touch fonts; FontScaleDpi does that, so DPI lands on both halves.
    ImGui::GetStyle().ScaleAllSizes(theme.dpiScale > 0.0f ? theme.dpiScale : 1.0f);
    ImGui::GetStyle().FontScaleDpi = theme.dpiScale > 0.0f ? theme.dpiScale : 1.0f;

    ImGui::GetIO().ConfigWindowsMoveFromTitleBarOnly = true;
}

} // namespace zephyr::ui
