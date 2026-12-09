#pragma once

// Login view. Pure drawing of a LoginState; the only thing it calls back into is
// the controller's submit/retry/extend. No HTTP, no Win32, no D3D, no state of
// its own beyond presentational animation (the fade and the details expander).
//
// The gate is one quiet column on black: a flat panel with a hairline border,
// the wordmark, one field, one primary action and a text link. The panel's
// height follows its content rather than a fixed box, and every child is laid
// out from an inner left edge and a shared inner width, so nothing can end up
// wider than the panel.

#include <imgui.h>

#include "UI/Login/LoginState.hpp"

namespace zephyr::ui::login {

class LoginController;

class LoginView {
public:
    /// DPI scale of the monitor the window is on. Applied to every token.
    void setScale(float scale);

    /// Draws the whole card inside the gate window (the title bar is chrome and
    /// already drawn by the host).
    void render(const LoginState& state, LoginController& controller);

    /// The Login button's rect from the last frame, in screen coordinates, as
    /// (min.x, min.y, max.x, max.y). Exists only so a test can click the real
    /// button rather than a re-derived approximation of its position.
    [[nodiscard]] ImVec4 loginButtonRect() const { return loginButtonRect_; }

    /// Client height the last frame's card needs, including the title bar and a
    /// small gap under the card, in the same units as glfwGetWindowSize. The
    /// card's height follows its content (the error block, the details
    /// expander, the extend link), so a fixed gate window would clip it: the
    /// host grows the window to this instead. Measured from the error block's
    /// target height, not its animated one, so the size does not chase the
    /// animation.
    [[nodiscard]] float requiredHeight() const { return requiredHeight_; }

private:
    /// Where one block draws and how wide it may be, all in screen coordinates.
    struct Layout {
        float x = 0.0f;
        float y = 0.0f;
        float innerWidth = 0.0f;
        float alpha = 1.0f;
        float scale = 1.0f;
    };

    float drawBrand(const Layout& layout) const;
    float drawLicenseInput(const LoginState& state, LoginController& controller,
                           const Layout& layout);
    float drawLoginButton(const LoginState& state, LoginController& controller,
                          const Layout& layout);
    /// Secondary action shown only when a lapsed license was found: redeems the
    /// input as an extend key. Drawn as a text link, not a second button, so it
    /// cannot compete with Activate. Returns its height (0 when hidden).
    float drawExtendLink(const LoginState& state, LoginController& controller,
                         const Layout& layout);
    /// `visibleHeight` is the animated block height; content is clipped to it.
    float drawErrorBlock(const LoginState& state, LoginController& controller,
                         const Layout& layout, float visibleHeight);
    float drawServerFooter(const LoginState& state, const Layout& layout) const;

    /// The height the error block wants when an error is present, so the card
    /// can grow to fit it and the motion stays smooth.
    float measureErrorBlock(const LoginError& error, float innerWidth) const;

    float scale_ = 1.0f;
    /// See requiredHeight(). Written every frame by render().
    float requiredHeight_ = 0.0f;
    /// Panel entrance, 0..1. Driven by approach() rather than value() so the
    /// very first frame really does start transparent instead of snapping to
    /// target.
    float appear_ = 0.0f;
    /// Last frame's input active state, for the focus border. One frame behind
    /// is exactly what the colour transition is for.
    bool inputFocused_ = false;
    bool wantFocus_ = true;
    bool detailsOpen_ = false;
    /// Whether this frame's click landed on an interactive child (the input, the
    /// Login button, a link). The card-wide "click puts the caret back" handler
    /// must not fire for those: `SetKeyboardFocusHere` next frame sends a
    /// nav-move request that clears the widget's ActiveId when it resolves, so a
    /// button that fires on release would never see its release. That is why the
    /// button used to work with Enter only.
    bool inputHovered_ = false;
    bool buttonHovered_ = false;
    bool bannerActionHovered_ = false;
    ImVec4 loginButtonRect_{0.0f, 0.0f, 0.0f, 0.0f};
};

} // namespace zephyr::ui::login
