#pragma once

// Design tokens for the login screen.
//
// The gate used to be a pile of literals: 400 here, 24 there, 3px for the accent
// bar and 14 for the radius, each one a separate guess. The result was a card
// whose pieces did not line up. Every number the login view draws with now comes
// from this struct, so the spacing is one scale (4/8/12/16/24/32), the radii are
// one pair (8/14) and the control heights are named once. Changing the look is a
// diff in this file, not a hunt through the render code.
//
// The composition is deliberately quiet: near-black surfaces, one hairline
// border, no halo, no accent bar, no gradient mark. The only colour on screen is
// a status colour, and only when something is wrong. The wordmark carries the
// brand instead of a tile, which is the simplest thing that still reads as a
// product rather than a bare form.
//
// Colours mirror the app's graphite palette (src/UI/UITheme.hpp) so the gate
// reads as one product with the app behind it. They are duplicated rather than
// read from the theme because the gate is drawn before any config is applied and
// its accent is not the configurable one -- the primary button needs a fill and
// a label that hold contrast together, which is a different pairing from the
// theme's interactive accent. They are plain float4 so the view converts them
// with one helper and no magic channels appear in the draw calls. If you change
// a surface here, change it in UITheme.hpp too.

#include <imgui.h>

namespace zephyr::ui::login {

struct Tokens {
    // Spacing scale.
    float spaceXs = 4.0f;
    float spaceSm = 8.0f;
    float spaceMd = 12.0f;
    float spaceLg = 16.0f;
    float spaceXl = 24.0f;
    float space2xl = 32.0f;

    // Radii.
    float radiusSm = 8.0f;
    float radiusLg = 14.0f;

    // Control and card sizes.
    float inputHeight = 42.0f;
    float buttonHeight = 44.0f;
    /// Hit height of a text link (the visible label is smaller).
    float linkHeight = 26.0f;
    float cardMinWidth = 300.0f;
    float cardMaxWidth = 400.0f;
    float cardWidthFraction = 0.74f;
    float panelPadding = 28.0f;
    float cardBottomPadding = 24.0f;
    float footerDotRadius = 2.5f;

    // Type sizes, as multipliers of the UI font size. The label sits a step
    // below body copy so the field's own value is the loudest thing in the form.
    float brandScale = 1.63f;
    float labelScale = 0.85f;
    float linkScale = 0.9f;
    float hintScale = 0.82f;
    float detailScale = 0.86f;

    // Motion. borderTransition is an approach() rate: ~120ms to settle, which is
    // the focus/error colour crossfade. The card fades in once, and the error
    // block grows to its measured height; there is no shake.
    float fadeSpeed = 15.0f;
    float borderTransition = 9.0f;

    // Surfaces. One step up from the window, one step up from the panel for the
    // field, one step down for the detail inset.
    float bg[4] = {0.020f, 0.020f, 0.024f, 1.0f};            // #050506
    float surface[4] = {0.039f, 0.039f, 0.047f, 1.0f};       // #0A0A0C
    float surfaceRaised[4] = {0.063f, 0.063f, 0.071f, 1.0f}; // #101012
    float inset[4] = {0.016f, 0.016f, 0.020f, 1.0f};         // #040405
    float surfaceHover[4] = {0.125f, 0.125f, 0.141f, 1.0f};  // #202024

    // Lines. Idle is a hairline you read as an edge, not as a frame.
    float border[4] = {0.110f, 0.110f, 0.125f, 1.0f};        // #1C1C20
    float borderStrong[4] = {0.173f, 0.173f, 0.196f, 1.0f};  // #2C2C32
    float borderFocus[4] = {0.541f, 0.541f, 0.576f, 1.0f};   // #8A8A93
    float borderError[4] = {0.957f, 0.247f, 0.369f, 1.0f};   // danger

    // Text.
    float text[4] = {0.949f, 0.949f, 0.965f, 1.0f};          // #F2F2F6
    float textMuted[4] = {0.549f, 0.549f, 0.588f, 1.0f};     // #8C8C96
    float textFaint[4] = {0.369f, 0.369f, 0.404f, 1.0f};     // #5E5E67

    // Accent (neutral grey) and its states.
    float accent[4] = {0.831f, 0.831f, 0.855f, 1.0f};        // #D4D4DA
    float accentHover[4] = {0.914f, 0.914f, 0.933f, 1.0f};   // #E9E9EE
    float accentActive[4] = {0.702f, 0.702f, 0.737f, 1.0f};  // #B3B3BC

    // Primary button. The fill is a light neutral and the label is near-black:
    // that pairing clears ~16:1, where a dark fill with a white label reads as a
    // disabled control at this size.
    float buttonFill[4] = {0.914f, 0.914f, 0.933f, 1.0f};       // #E9E9EE
    float buttonFillHover[4] = {0.973f, 0.973f, 0.980f, 1.0f};  // #F8F8FA
    float buttonFillActive[4] = {0.820f, 0.820f, 0.843f, 1.0f}; // #D1D1D7
    float buttonText[4] = {0.031f, 0.031f, 0.039f, 1.0f};       // #08080A
    /// An empty field leaves the action visibly inert rather than hiding it.
    float disabledFill[4] = {0.071f, 0.071f, 0.078f, 1.0f};     // #121214
    float disabledText[4] = {0.369f, 0.369f, 0.404f, 1.0f};     // textFaint

    // Status. The online dot stays neutral so the only colour on the gate means
    // "attention"; a healthy server needs no hue of its own.
    float danger[4] = {0.957f, 0.247f, 0.369f, 1.0f};        // #F43F5E
    float warning[4] = {0.984f, 0.749f, 0.141f, 1.0f};       // #FBBF24
    float online[4] = {0.369f, 0.369f, 0.404f, 1.0f};        // textFaint
    float offline[4] = {0.957f, 0.247f, 0.369f, 1.0f};
    float unknown[4] = {0.369f, 0.369f, 0.404f, 1.0f};       // textFaint
};

/// The single token set. Immutable, so it is not global state: nothing writes to
/// it, it is just data with a name.
inline constexpr Tokens kTokens{};

/// Token colour to an ImGui packed colour, with an optional alpha multiplier for
/// the card fade.
inline ImU32 color(const float* c, float alpha = 1.0f) {
    return ImGui::ColorConvertFloat4ToU32(ImVec4(c[0], c[1], c[2], c[3] * alpha));
}

} // namespace zephyr::ui::login
