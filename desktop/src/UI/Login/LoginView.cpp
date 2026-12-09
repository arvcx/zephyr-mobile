#include "UI/Login/LoginView.hpp"

#include <algorithm>

#include "Core/Version.hpp"
#include "UI/Login/LoginController.hpp"
#include "UI/Login/LoginTokens.hpp"
#include "UI/UIAnim.hpp"
#include "UI/UIFonts.hpp"
#include "UI/UIIcons.hpp"

namespace zephyr::ui::login {

namespace {

constexpr float kTwoPi = 6.28318530717958647692f;

ImVec4 toVec(const float* c, float alpha = 1.0f) {
    return ImVec4(c[0], c[1], c[2], c[3] * alpha);
}

ImVec4 lerpColor(const ImVec4& a, const ImVec4& b, float t) {
    return ImVec4(a.x + (b.x - a.x) * t, a.y + (b.y - a.y) * t, a.z + (b.z - a.z) * t,
                  a.w + (b.w - a.w) * t);
}

/// Pushes `font` at `ratio` x the base UI size, in the form TextStyleScope uses:
/// PushFont takes the unscaled base size and ImGui multiplies by FontScaleDpi
/// itself, so the on-screen pixel size is divided back down before pushing.
/// The face stays the caller's (title/mono/bold have no TextStyle equivalent),
/// and the ratio keeps the intended size, so measure and draw stay in sync.
struct ScaledFontScope {
    ScaledFontScope(ImFont* font, float ratio) {
        ImGuiStyle& style = ImGui::GetStyle();
        const float dpi = style.FontScaleDpi;
        const float pixels = style.FontSizeBase * (dpi > 0.0f ? dpi : 1.0f) * ratio;
        ImGui::PushFont(font, dpi > 0.0f ? pixels / dpi : pixels);
    }
    ~ScaledFontScope() { ImGui::PopFont(); }
    ScaledFontScope(const ScaledFontScope&) = delete;
    ScaledFontScope& operator=(const ScaledFontScope&) = delete;
};

/// A text link: a borderless button whose label this file draws, so the hover
/// state can brighten the text and underline it without a second widget. Using
/// ImGui::Button rather than InvisibleButton keeps keyboard activation and the
/// nav highlight. `width` 0 sizes the hit area to the label; a positive value
/// stretches it across the card, with the label centred. `strong` keeps the
/// label at full contrast (the recovery action), otherwise it stays muted until
/// hovered. `hoveredOut` lets the caller fold the link into the card-wide
/// click-to-focus guard.
bool textLink(const char* label, const char* id, float alpha, float scale, float fontScale,
              bool strong, float width, bool* hoveredOut = nullptr) {
    const Tokens& t = kTokens;
    ScaledFontScope fontScope(uiFont(), fontScale);
    const ImVec2 textSize = ImGui::CalcTextSize(label);
    const ImVec2 pad(t.spaceXs * scale, 2.0f * scale);
    const float itemH = std::max(textSize.y + pad.y * 2.0f, t.linkHeight * scale);
    const ImVec2 size(width > 0.0f ? width : textSize.x + pad.x * 2.0f, itemH);

    ImGui::PushStyleVar(ImGuiStyleVar_FrameRounding, 6.0f * scale);
    ImGui::PushStyleVar(ImGuiStyleVar_FrameBorderSize, 0.0f);
    ImGui::PushStyleColor(ImGuiCol_Button, ImVec4(0.0f, 0.0f, 0.0f, 0.0f));
    // A text link changes its label colour and gains an underline; a filled
    // hover pill would read as the outlined secondary button this replaced.
    ImGui::PushStyleColor(ImGuiCol_ButtonHovered, ImVec4(0.0f, 0.0f, 0.0f, 0.0f));
    ImGui::PushStyleColor(ImGuiCol_ButtonActive, ImVec4(0.0f, 0.0f, 0.0f, 0.0f));
    // The button's own label is invisible; this file paints the text below.
    ImGui::PushStyleColor(ImGuiCol_Text, ImVec4(0.0f, 0.0f, 0.0f, 0.0f));
    const bool pressed = ImGui::Button(id, size);
    const bool hovered = ImGui::IsItemHovered();
    const ImVec2 mn = ImGui::GetItemRectMin();
    const ImVec2 sz = ImGui::GetItemRectSize();
    const ImVec2 textPos(mn.x + (sz.x - textSize.x) * 0.5f,
                         mn.y + (sz.y - textSize.y) * 0.5f);
    ImDrawList* draw = ImGui::GetWindowDrawList();
    draw->AddText(textPos, color(strong || hovered ? t.text : t.textMuted, alpha), label);
    if (hovered) {
        draw->AddLine(ImVec2(textPos.x, textPos.y + textSize.y - 0.5f * scale),
                      ImVec2(textPos.x + textSize.x, textPos.y + textSize.y - 0.5f * scale),
                      color(t.text, alpha * 0.55f), 1.0f * scale);
    }
    ImGui::PopStyleColor(4);
    ImGui::PopStyleVar(2);

    if (hoveredOut != nullptr) {
        *hoveredOut = *hoveredOut || hovered;
    }
    return pressed;
}

} // namespace

void LoginView::setScale(float scale) { scale_ = scale > 0.0f ? scale : 1.0f; }

void LoginView::render(const LoginState& state, LoginController& controller) {
    const Tokens& t = kTokens;
    const float s = scale_;
    ImDrawList* draw = ImGui::GetWindowDrawList();

    inputHovered_ = false;
    buttonHovered_ = false;
    bannerActionHovered_ = false;

    const ImVec2 regionMin = ImGui::GetCursorScreenPos();
    const ImVec2 avail = ImGui::GetContentRegionAvail();
    const float regionH = ImGui::GetWindowHeight() - ImGui::GetCursorPosY();

    const float base = ImGui::GetFontSize();
    const float brandRatio = fontMetrics().title / fontMetrics().ui;

    // One column, narrower than the window: a form reads better at a measure
    // below 400 logical pixels than stretched across a dialog.
    const float cardWidth =
        std::clamp(avail.x * t.cardWidthFraction, t.cardMinWidth * s, t.cardMaxWidth * s);
    const float pad = t.panelPadding * s;
    const float inner = cardWidth - pad * 2.0f;

    // Fade in, once, the first time the gate is shown. approach() with a member
    // term means frame one is genuinely at 0, which value() would snap past.
    const float appear = anim::approach(appear_, 1.0f, t.fadeSpeed);
    appear_ = appear;

    // Content measures. Kept in one place so the panel height, the window height
    // the host asks for and the vertical placement agree exactly.
    float titleLineH = 0.0f;
    {
        ScaledFontScope fontScope(titleFont(), brandRatio);
        titleLineH = ImGui::GetTextLineHeight();
    }
    const char* subtitle = "Enter your license key to continue.";
    const float subtitleH = ImGui::CalcTextSize(subtitle, nullptr, false, inner).y;
    const float brandH = titleLineH + t.spaceSm * s + subtitleH;

    const float labelH = base * t.labelScale;
    const float inputBlockH = labelH + t.spaceSm * s + t.inputHeight * s;
    const float buttonH = t.buttonHeight * s;
    const float linkH = t.linkHeight * s;

    float footerH = 0.0f;
    {
        ScaledFontScope fontScope(uiFont(), t.hintScale);
        footerH = ImGui::GetTextLineHeight();
    }

    const float bannerTarget = state.error ? measureErrorBlock(*state.error, inner) : 0.0f;
    const float bannerH = anim::value("login.banner", bannerTarget, 14.0f);
    const bool showBanner = state.error.has_value() && bannerH > 0.5f;

    // Vertical rhythm. The form is one column: brand -> field -> action, then
    // the optional extend link, the optional error block and the status line.
    const float gapBrand = t.spaceXl * s;
    const float gapButton = t.spaceLg * s;
    const float gapLink = t.spaceSm * s;
    const float gapBanner = t.spaceLg * s;
    const float gapFooter = t.spaceXl * s;

    // A lapsed license adds a text link under Activate. Its height is reserved
    // only when it will actually draw, so the panel does not grow for users who
    // are seeing the gate for the first time.
    const float extendH = state.expiredPrior ? linkH : 0.0f;

    const float cardH = pad + brandH + gapBrand + inputBlockH + gapButton + buttonH +
                        (extendH > 0.0f ? gapLink + extendH : 0.0f) +
                        (showBanner ? gapBanner + bannerH + gapBanner : 0.0f) +
                        t.cardBottomPadding * s;

    const float targetCardH = pad + brandH + gapBrand + inputBlockH + gapButton + buttonH +
                              (extendH > 0.0f ? gapLink + extendH : 0.0f) +
                              (state.error ? gapBanner + bannerTarget + gapBanner : 0.0f) +
                              t.cardBottomPadding * s;

    // The status line lives under the panel, not inside it: the panel is the
    // form, and a reachability dot belongs to the window. Its space is always
    // reserved (even while the status is Unknown) so the form never moves when
    // the first attempt turns the status from Unknown to Checking.
    const float footerBlockH = gapFooter + footerH;
    const float cardMargin = t.spaceXl * s;
    requiredHeight_ = (regionMin.y - ImGui::GetWindowPos().y) + targetCardH + footerBlockH +
                      cardMargin * 2.0f;

    // Centre the card and its status line as one block, with the same margin
    // above and below.
    const float blockH = cardH + footerBlockH;
    const float cardX = regionMin.x + (avail.x - cardWidth) * 0.5f;
    const float cardY = regionMin.y + std::max(0.0f, (regionH - blockH) * 0.5f);

    const ImVec2 cardMin(cardX, cardY);
    const ImVec2 cardMax(cardX + cardWidth, cardY + cardH);

    // A flat panel, one hairline, no halo and no accent bar: the content is the
    // only thing with contrast.
    draw->AddRectFilled(cardMin, cardMax, color(t.surface, appear), t.radiusLg * s);
    draw->AddRect(cardMin, cardMax, color(t.border, appear), t.radiusLg * s, 0, 1.0f * s);

    Layout layout;
    layout.x = cardMin.x + pad;
    layout.y = cardMin.y + pad;
    layout.innerWidth = inner;
    layout.alpha = appear;
    layout.scale = s;

    layout.y += drawBrand(layout) + gapBrand;
    layout.y += drawLicenseInput(state, controller, layout) + gapButton;
    layout.y += drawLoginButton(state, controller, layout);
    if (extendH > 0.0f) {
        layout.y += gapLink;
        layout.y += drawExtendLink(state, controller, layout);
    }
    if (showBanner) {
        layout.y += gapBanner;
        layout.y += drawErrorBlock(state, controller, layout, bannerH) + gapBanner;
    }

    // The status line is drawn under the panel. `layout` is reused rather than
    // advanced so the card's height and the footer's position cannot disagree:
    // the footer starts from `cardMax.y`, which is the real card bottom.
    Layout footerLayout = layout;
    footerLayout.y = cardMax.y + gapFooter;
    drawServerFooter(state, footerLayout);

    // A click on the panel's empty space puts the caret back in the box: typing
    // a code is the only thing to do here. It must not fire when the click
    // landed on a child, though. Wanting focus issues SetKeyboardFocusHere next
    // frame, whose nav-move request clears the child's ActiveId when it
    // resolves, so a button that fires on mouse release would lose its release
    // and never press.
    if (!state.submitting() && ImGui::IsMouseClicked(ImGuiMouseButton_Left) &&
        ImGui::IsMouseHoveringRect(cardMin, cardMax, true) && !inputHovered_ &&
        !buttonHovered_ && !bannerActionHovered_) {
        wantFocus_ = true;
    }
}

float LoginView::drawBrand(const Layout& L) const {
    const Tokens& t = kTokens;
    const float s = L.scale;
    ImDrawList* draw = ImGui::GetWindowDrawList();
    const float brandRatio = fontMetrics().title / fontMetrics().ui;

    // The wordmark is the brand on the gate. A tile carried a gradient and a
    // monogram for the same job; at this size the type alone is the quieter,
    // more confident version of it.
    float titleLineH = 0.0f;
    ImVec2 nameSize;
    {
        ScaledFontScope fontScope(titleFont(), brandRatio);
        titleLineH = ImGui::GetTextLineHeight();
        nameSize = ImGui::CalcTextSize(ZEPHYR_DISPLAY_NAME);
    }
    draw->AddText(ImVec2(L.x + (L.innerWidth - nameSize.x) * 0.5f, L.y),
                  color(t.text, L.alpha), ZEPHYR_DISPLAY_NAME);

    // Subtitle: one centred line when it fits, wrapped and centred when the
    // panel is very narrow.
    const char* subtitle = "Enter your license key to continue.";
    const float subY = L.y + titleLineH + t.spaceSm * s;
    const ImVec2 oneLine = ImGui::CalcTextSize(subtitle);
    if (oneLine.x <= L.innerWidth) {
        draw->AddText(ImVec2(L.x + (L.innerWidth - oneLine.x) * 0.5f, subY),
                      color(t.textMuted, L.alpha), subtitle);
    } else {
        ImGui::SetCursorScreenPos(ImVec2(L.x, subY));
        ImGui::PushTextWrapPos(L.x + L.innerWidth);
        ImGui::PushStyleColor(ImGuiCol_Text, toVec(t.textMuted, L.alpha));
        ImGui::TextUnformatted(subtitle);
        ImGui::PopStyleColor();
        ImGui::PopTextWrapPos();
    }

    const float subtitleH = ImGui::CalcTextSize(subtitle, nullptr, false, L.innerWidth).y;
    return titleLineH + t.spaceSm * s + subtitleH;
}

float LoginView::drawLicenseInput(const LoginState& state, LoginController& controller,
                                  const Layout& L) {
    const Tokens& t = kTokens;
    const float s = L.scale;
    const float base = ImGui::GetFontSize();
    ImDrawList* draw = ImGui::GetWindowDrawList();

    float labelH = 0.0f;
    {
        ScaledFontScope fontScope(uiFont(), t.labelScale);
        labelH = ImGui::GetFontSize();
    }
    draw->AddText(ImVec2(L.x, L.y), color(t.textMuted, L.alpha), "License key");

    const float inputY = L.y + labelH + t.spaceSm * s;
    const float inputH = t.inputHeight * s;

    // Border colour transitions between idle, focused and error.
    const bool hasError = state.error.has_value();
    const float focusT = anim::value("lg.focus", inputFocused_ ? 1.0f : 0.0f, t.borderTransition);
    const float errT = anim::value("lg.error", hasError ? 1.0f : 0.0f, t.borderTransition);
    ImVec4 border = toVec(t.border, L.alpha);
    border = lerpColor(border, toVec(t.borderFocus, L.alpha), focusT);
    border = lerpColor(border, toVec(t.borderError, L.alpha), errT);

    ImGui::SetCursorScreenPos(ImVec2(L.x, inputY));
    ImGui::SetNextItemWidth(L.innerWidth);
    // One hairline border and no outer ring. FrameBorderSize is set here, not
    // inherited, so the field can never pick up a second ring from the theme; the
    // horizontal padding is the spec's 12px. The other half of "no outer ring" is
    // the nav cursor suppressed around the widget below: since 1.93
    // ImGuiCol_NavHighlight is an alias of ImGuiCol_NavCursor, and the theme sets
    // that to the accent at 45%, so auto-focusing this field used to paint a
    // second rounded rect four pixels outside its own border.
    ImGui::PushStyleVar(ImGuiStyleVar_FrameRounding, t.radiusSm * s);
    ImGui::PushStyleVar(ImGuiStyleVar_FrameBorderSize, 1.0f * s);
    ImGui::PushStyleVar(ImGuiStyleVar_FramePadding,
                        ImVec2(t.spaceMd * s, std::max(0.0f, (inputH - base) * 0.5f)));
    ImGui::PushStyleColor(ImGuiCol_FrameBg, toVec(t.surfaceRaised, L.alpha));
    ImGui::PushStyleColor(ImGuiCol_FrameBgHovered, toVec(t.surfaceRaised, L.alpha));
    ImGui::PushStyleColor(ImGuiCol_FrameBgActive, toVec(t.surfaceRaised, L.alpha));
    ImGui::PushStyleColor(ImGuiCol_Border, border);
    ImGui::PushStyleColor(ImGuiCol_Text, toVec(t.text, L.alpha));
    ImGui::PushStyleColor(ImGuiCol_TextDisabled, toVec(t.textMuted, L.alpha * 0.8f));
    ImGui::PushStyleColor(ImGuiCol_InputTextCursor, toVec(t.accent, L.alpha));

    if (wantFocus_) {
        ImGui::SetKeyboardFocusHere();
        wantFocus_ = false;
    }
    char* buffer = controller.inputBuffer();
    bool submitted = false;
    bool hasNonSpace = false;
    {
        const char* b = buffer;
        if (b != nullptr) {
            for (size_t k = 0; b[k] != 0; ++k) {
                if (static_cast<unsigned char>(b[k]) > 32) {
                    hasNonSpace = true;
                    break;
                }
            }
        }
    }
    // The field's own border already says idle/focused/error, so the keyboard
    // nav cursor would only double it. It stays on the buttons, where it is the
    // only focus indication.
    ImGui::PushStyleColor(ImGuiCol_NavCursor, ImVec4(0.0f, 0.0f, 0.0f, 0.0f));
    if (buffer != nullptr) {
        submitted = ImGui::InputTextWithHint(
            "##license_code", "XXXX-XXXX-XXXX", buffer, sizeof(LoginState::licenseCode),
            ImGuiInputTextFlags_AutoSelectAll | ImGuiInputTextFlags_EnterReturnsTrue |
                (controller.running() ? ImGuiInputTextFlags_ReadOnly : 0));
    }

    inputFocused_ = ImGui::IsItemActive();
    inputHovered_ = ImGui::IsItemHovered();
    ImGui::PopStyleColor(8);
    ImGui::PopStyleVar(3);
    if (inputFocused_) {
        ImGui::SetMouseCursor(ImGuiMouseCursor_TextInput);
    }
    if (submitted && !controller.running() && hasNonSpace) {
        controller.submit();
    }
    return labelH + t.spaceSm * s + inputH;
}

float LoginView::drawLoginButton(const LoginState& state, LoginController& controller,
                                 const Layout& L) {
    const Tokens& t = kTokens;
    const float s = L.scale;
    const float height = t.buttonHeight * s;
    ImDrawList* draw = ImGui::GetWindowDrawList();
    const bool running = controller.running();
    bool hasNonSpace = false;
    {
        const char* b = controller.inputBuffer();
        if (b != nullptr) {
            for (size_t k = 0; b[k] != 0; ++k) {
                if (static_cast<unsigned char>(b[k]) > 32) {
                    hasNonSpace = true;
                    break;
                }
            }
        }
    }
    const bool disabled = running || (!hasNonSpace && controller.inputEmpty());

    // Three visually distinct states, painted explicitly rather than left to
    // BeginDisabled: idle is the solid light neutral with a near-black label,
    // busy keeps a light fill under the spinner, and empty is a faint panel with
    // muted text.
    ImVec4 fill;
    ImVec4 hover;
    ImVec4 active;
    const float* labelColor = t.buttonText;
    if (running) {
        fill = toVec(t.buttonFillActive, L.alpha);
        hover = fill;
        active = fill;
    } else if (disabled) {
        fill = toVec(t.disabledFill, L.alpha);
        hover = fill;
        active = fill;
        labelColor = t.disabledText;
    } else {
        fill = toVec(t.buttonFill, L.alpha);
        hover = toVec(t.buttonFillHover, L.alpha);
        active = toVec(t.buttonFillActive, L.alpha);
    }

    ImGui::SetCursorScreenPos(ImVec2(L.x, L.y));
    ImGui::PushStyleVar(ImGuiStyleVar_FrameRounding, t.radiusSm * s);
    // The global FrameBorderSize draws a hairline around every framed widget;
    // this button is a solid fill and a border on it reads as a second, offset
    // edge.
    ImGui::PushStyleVar(ImGuiStyleVar_FrameBorderSize, 0.0f);
    ImGui::PushStyleColor(ImGuiCol_Button, fill);
    ImGui::PushStyleColor(ImGuiCol_ButtonHovered, hover);
    ImGui::PushStyleColor(ImGuiCol_ButtonActive, active);
    // The label is painted below so the busy state can draw the spinner and the
    // text as one centred group. Passing it to Button would centre the text on
    // its own and leave the spinner sitting on top of the first letter.
    ImGui::PushStyleColor(ImGuiCol_Text, ImVec4(0.0f, 0.0f, 0.0f, 0.0f));
    const bool pressed = ImGui::Button("##activate", ImVec2(L.innerWidth, height));
    buttonHovered_ = ImGui::IsItemHovered();
    const ImVec2 rmin = ImGui::GetItemRectMin();
    const ImVec2 rmax = ImGui::GetItemRectMax();
    loginButtonRect_ = ImVec4(rmin.x, rmin.y, rmax.x, rmax.y);
    ImGui::PopStyleColor(4);
    ImGui::PopStyleVar(2);

    {
        ScaledFontScope fontScope(boldFont(), 1.0f);
        const char* label = running ? "Activating..." : "Activate";
        if (state.phase == LoginPhase::AwaitingDiscord) {
            label = "Waiting for Discord approval";
        }
        const ImVec2 labelSize = ImGui::CalcTextSize(label);
        const float radius = 6.5f * s;
        const float gap = t.spaceSm * s;
        const float groupW = running ? radius * 2.0f + gap + labelSize.x : labelSize.x;
        const float groupX = rmin.x + (L.innerWidth - groupW) * 0.5f;
        const float centerY = rmin.y + height * 0.5f;
        const float textX = running ? groupX + radius * 2.0f + gap : groupX;

        if (running) {
            const ImVec2 center(groupX + radius, centerY);
            const float phase = anim::clock() * 6.0f;
            // A faint track makes the arc read as a spinner rather than a random
            // curve, and it is dark because the fill behind it is light. The arc is
            // deliberately shorter than half a turn: a near-closed ring reads as a
            // static "C" at this size.
            draw->PathArcTo(center, radius, 0.0f, kTwoPi, 32);
            draw->PathStroke(color(t.buttonText, L.alpha * 0.20f), 0, 1.5f * s);
            draw->PathArcTo(center, radius, phase, phase + 2.8f, 20);
            draw->PathStroke(color(t.buttonText, L.alpha), 0, 2.2f * s);
        }
        draw->AddText(ImVec2(textX, centerY - labelSize.y * 0.5f),
                      color(labelColor, L.alpha), label);
    }

    if (!running && !disabled && ImGui::IsItemHovered()) {
        ImGui::SetMouseCursor(ImGuiMouseCursor_Hand);
    }
    if (pressed && !disabled && hasNonSpace) {
        controller.submit();
    }
    return height;
}

float LoginView::drawExtendLink(const LoginState& state, LoginController& controller,
                                const Layout& L) {
    const Tokens& t = kTokens;
    const float s = L.scale;
    (void)state;

    const bool running = controller.running();
    bool hasNonSpace = false;
    {
        const char* b = controller.inputBuffer();
        if (b != nullptr) {
            for (size_t k = 0; b[k] != 0; ++k) {
                if (static_cast<unsigned char>(b[k]) > 32) {
                    hasNonSpace = true;
                    break;
                }
            }
        }
    }

    ImGui::SetCursorScreenPos(ImVec2(L.x, L.y));
    bool hovered = false;
    const bool pressed = textLink("Extend with a key", "##extend_key", L.alpha, s, t.linkScale,
                                  false, L.innerWidth, &hovered);
    buttonHovered_ = buttonHovered_ || hovered;
    if (hovered) {
        ImGui::SetMouseCursor(ImGuiMouseCursor_Hand);
    }
    if (pressed && !running && hasNonSpace) {
        controller.extend();
    }
    return t.linkHeight * s;
}

float LoginView::measureErrorBlock(const LoginError& error, float innerWidth) const {
    const Tokens& t = kTokens;
    const float s = scale_;
    const float base = ImGui::GetFontSize();
    const float iconW = base;
    const float textW = innerWidth - (iconW + t.spaceSm * s);

    const float titleH = ImGui::CalcTextSize(error.title.c_str(), nullptr, false, textW).y;
    const bool row = error.network || error.hasDetail;

    // Must be the same height `textLink` actually occupies, or the animated clip
    // cuts the bottom off the action row. `textLink` floors its item at
    // `linkHeight`; the old `GetTextLineHeight() + spaceXs` was shorter than that
    // and clipped ~15px at 150% DPI.
    const float linkH = t.linkHeight * s;

    float detailsH = 0.0f;
    if (detailsOpen_ && error.hasDetail) {
        float detailH = 0.0f;
        {
            ScaledFontScope fontScope(monoFont(), t.detailScale);
            detailH = ImGui::CalcTextSize(error.detail.c_str(), nullptr, false,
                                          textW - t.spaceMd * s * 2.0f)
                          .y;
        }
        const float blockH = detailH + t.spaceMd * s * 2.0f;
        detailsH = t.spaceSm * s + blockH + t.spaceXs * s + linkH;
    }

    return titleH + (row ? t.spaceSm * s + linkH : 0.0f) + detailsH;
}

float LoginView::drawErrorBlock(const LoginState& state, LoginController& controller,
                                const Layout& L, float visibleHeight) {
    if (!state.error.has_value() || visibleHeight <= 1.0f) {
        return visibleHeight;
    }
    const LoginError& error = *state.error;
    const Tokens& t = kTokens;
    const float s = L.scale;
    const float base = ImGui::GetFontSize();
    ImDrawList* draw = ImGui::GetWindowDrawList();

    const float x = L.x;
    const float y = L.y;
    const float w = L.innerWidth;
    const float h = visibleHeight;
    const float iconW = base;
    const float textX = x + iconW + t.spaceSm * s;
    const float textW = w - (iconW + t.spaceSm * s);

    // The block is type, one red glyph and text links. No filled red panel: the
    // error is already carried by the field's border and this line, and a large
    // red box at this size shouts louder than the form it belongs to.
    draw->PushClipRect(ImVec2(x, y), ImVec2(x + w, y + h), true);
    draw->AddText(ImVec2(x, y), color(t.danger, L.alpha), icon::Warning);

    ImGui::SetCursorScreenPos(ImVec2(textX, y));
    ImGui::PushTextWrapPos(textX + textW);
    ImGui::PushStyleColor(ImGuiCol_Text, toVec(t.text, L.alpha));
    ImGui::TextUnformatted(error.title.c_str());
    ImGui::PopStyleColor();
    ImGui::PopTextWrapPos();
    float ty = y + ImGui::GetItemRectSize().y;

    const float linkH = t.linkHeight * s;
    if (error.network || error.hasDetail) {
        ty += t.spaceSm * s;
        // `textLink` pads its label horizontally, so start the first hit area one
        // pad to the left: the label itself then lines up with the title above.
        float bx = textX - t.spaceXs * s;
        if (error.network) {
            ImGui::SetCursorScreenPos(ImVec2(bx, ty));
            if (textLink("Try again", "##try_again", L.alpha, s, t.linkScale, true, 0.0f,
                         &bannerActionHovered_)) {
                controller.retry();
            }
            bx += ImGui::GetItemRectSize().x + t.spaceXs * s;
        }
        if (error.hasDetail) {
            ImGui::SetCursorScreenPos(ImVec2(bx, ty));
            if (textLink(detailsOpen_ ? "Hide details" : "Details", "##details", L.alpha, s,
                         t.linkScale, false, 0.0f, &bannerActionHovered_)) {
                detailsOpen_ = !detailsOpen_;
            }
        }
        ty += linkH;
    }

    if (detailsOpen_ && error.hasDetail) {
        ty += t.spaceSm * s;
        float blockH = 0.0f;
        {
            ScaledFontScope fontScope(monoFont(), t.detailScale);
            const float innerText = textW - t.spaceMd * s * 2.0f;
            const float detailH =
                ImGui::CalcTextSize(error.detail.c_str(), nullptr, false, innerText).y;
            blockH = detailH + t.spaceMd * s * 2.0f;
            draw->AddRectFilled(ImVec2(textX, ty), ImVec2(textX + textW, ty + blockH),
                                color(t.inset, L.alpha), t.radiusSm * 0.75f * s);
            draw->AddRect(ImVec2(textX, ty), ImVec2(textX + textW, ty + blockH),
                          color(t.border, L.alpha), t.radiusSm * 0.75f * s, 0, 1.0f * s);
            draw->PushClipRect(ImVec2(textX, ty), ImVec2(textX + textW, ty + blockH), true);
            ImGui::SetCursorScreenPos(ImVec2(textX + t.spaceMd * s, ty + t.spaceMd * s));
            ImGui::PushTextWrapPos(textX + textW - t.spaceMd * s);
            ImGui::PushStyleColor(ImGuiCol_Text, toVec(t.textMuted, L.alpha));
            ImGui::TextUnformatted(error.detail.c_str());
            ImGui::PopStyleColor();
            ImGui::PopTextWrapPos();
            draw->PopClipRect();
        }
        ty += blockH + t.spaceXs * s;

        ImGui::SetCursorScreenPos(ImVec2(textX, ty));
        if (textLink(icon::label(icon::Copy, "Copy"), "##copy", L.alpha, s, t.linkScale, false,
                     0.0f, &bannerActionHovered_)) {
            ImGui::SetClipboardText(error.detail.c_str());
        }
    }

    draw->PopClipRect();
    return visibleHeight;
}

float LoginView::drawServerFooter(const LoginState& state, const Layout& L) const {
    const Tokens& t = kTokens;
    const float s = L.scale;
    ImDrawList* draw = ImGui::GetWindowDrawList();

    ScaledFontScope fontScope(uiFont(), t.hintScale);
    const float lineH = ImGui::GetTextLineHeight();

    const float* dotColor = t.unknown;
    const char* status = "";
    switch (state.server) {
    case ServerStatus::Online:
        dotColor = t.online;
        status = "Connected";
        break;
    case ServerStatus::Offline:
        dotColor = t.offline;
        status = "Unreachable";
        break;
    case ServerStatus::Checking:
        dotColor = t.warning;
        status = "Checking...";
        break;
    case ServerStatus::Unknown:
        break;
    }

    if (status[0] != '\0') {
        const float dotR = t.footerDotRadius * s;
        // The footer reports reachability only. The activation host is never
        // shown: it is the same endpoint every copy of the app talks to, and
        // printing it on the gate hands it to anyone who opens the program.
        const ImVec2 textSize = ImGui::CalcTextSize(status);
        const float totalW = dotR * 2.0f + t.spaceSm * s + textSize.x;
        const float startX = L.x + (L.innerWidth - totalW) * 0.5f;
        const float cy = L.y + lineH * 0.5f;
        draw->AddCircleFilled(ImVec2(startX + dotR, cy), dotR, color(dotColor, L.alpha));
        draw->AddText(ImVec2(startX + dotR * 2.0f + t.spaceSm * s, L.y),
                      color(t.textMuted, L.alpha), status);
    }
    return lineH;
}

} // namespace zephyr::ui::login
