#include "UI/UINotify.hpp"

#include <algorithm>
#include <cstdint>
#include <deque>

#include <imgui.h>

#include "UI/UIAnim.hpp"
#include "UI/UIIcons.hpp"
#include "UI/UITheme.hpp"

namespace zephyr::ui {

namespace {

/// How long a message stays before it starts to leave. Long enough to read a
/// line of command output, short enough that a queue does not become a log.
constexpr float kHoldSeconds = 3.6f;
/// The fade and the slide, in and out.
constexpr float kFadeSeconds = 0.32f;
/// Beyond this the queue retires its oldest entry. Four stacked messages is
/// already more than a person reads in one sitting.
constexpr size_t kMaxToasts = 4;
/// Longer text is cut. A toast is a summary; the full text of a command is
/// still in the console.
constexpr size_t kMaxText = 260;

struct Toast {
    /// Stable for the toast's whole life, so its slide key is too. A loop
    /// index would change the moment a toast below it left, and the survivors
    /// would jump instead of easing.
    uint64_t serial = 0;
    std::string text;
    StatusKind kind = StatusKind::Neutral;
    /// Seconds since it was queued, advanced by the frame delta rather than a
    /// wall clock, so a stalled frame cannot skip the whole animation.
    float age = 0.0f;
    /// Set once it starts leaving. Hovering clears it, which is what makes it
    /// possible to read something that arrives as you reach for it.
    bool retiring = false;
};

std::deque<Toast>& queue() {
    static std::deque<Toast> toasts;
    return toasts;
}

uint64_t g_nextSerial = 1;

/// Sum of the heights of the toasts already placed this frame, so the next one
/// can be stacked above them without a measuring pass.
float g_stackHeight = 0.0f;

float toastWidth() {
    return std::clamp(ImGui::GetIO().DisplaySize.x * 0.30f, 200.0f, 320.0f);
}

const char* kindGlyph(StatusKind kind) {
    switch (kind) {
    case StatusKind::Running:
    case StatusKind::Success:
        return icon::Ok;
    case StatusKind::Warning:
        return icon::Warning;
    case StatusKind::Error:
        return icon::Error;
    case StatusKind::Idle:
    case StatusKind::Neutral:
        break;
    }
    return icon::Info;
}

} // namespace

void notify(const std::string& text, StatusKind kind) {
    if (text.empty()) {
        return;
    }
    std::deque<Toast>& toasts = queue();
    if (toasts.size() >= kMaxToasts) {
        toasts.pop_front();
    }
    Toast toast;
    toast.serial = g_nextSerial++;
    toast.text = text.size() > kMaxText ? text.substr(0, kMaxText - 1) + "\xE2\x80\xA6" : text;
    toast.kind = kind;
    toasts.push_back(std::move(toast));
}


void drawNotifications() {
    std::deque<Toast>& toasts = queue();
    if (toasts.empty()) {
        return;
    }

    const ImGuiViewport* viewport = ImGui::GetMainViewport();
    const ImGuiStyle& style = ImGui::GetStyle();
    const Palette p = palette();
    const float width = toastWidth();
    const float margin = style.WindowPadding.x * 1.5f;
    const float right = viewport->Pos.x + viewport->Size.x - margin;
    // Above the workspace status bar: a toast that covers the selected bot's
    // state is hiding the context of the action it is confirming.
    const float bottom =
        viewport->Pos.y + viewport->Size.y - margin - statusBarHeight();
    const float slide = width * 0.16f;

    g_stackHeight = 0.0f;

    // Oldest first, each placed above the last: the stack grows upward, the way
    // notifications do, and every height is known before the next is placed.
    for (Toast& toast : toasts) {
        toast.age += anim::delta();
        if (!toast.retiring && toast.age > kHoldSeconds) {
            toast.retiring = true;
        }
        const float opacity =
            toast.retiring
                ? std::clamp(1.0f - (toast.age - kHoldSeconds) / kFadeSeconds, 0.0f, 1.0f)
                : 1.0f;

        // One motion for the whole life of the toast: it comes in from the
        // right and leaves the same way, which is easier to read than two
        // different ideas.
        const float eased = anim::ease(opacity);
        const float y = anim::value("toast." + std::to_string(toast.serial) + ".y",
                                    bottom - g_stackHeight, 16.0f);
        const float x = right - width + slide * (1.0f - eased);

        // The pivot is the toast's bottom-left, so the window grows upward from
        // the anchor. Without it the window's top sits at the anchor and the
        // first toast is drawn entirely below the viewport: stack height starts
        // at zero, so "anchor minus stack" is the bottom edge of the screen and
        // the toast hangs off it. The pivot makes the anchor the bottom edge,
        // which is what a bottom-right stack means.
        ImGui::SetNextWindowPos(ImVec2(x, y), ImGuiCond_Always, ImVec2(0.0f, 1.0f));
        // A fixed width, in pixels, with the height left to auto-fit. An
        // auto-resize window with no width constraint wraps its text at its own
        // (near zero) content width, which turns one sentence into a tall column
        // that runs off the bottom of the screen. The wrap point is this width
        // minus the padding, so the two never disagree.
        const float innerWidth = width - style.WindowPadding.x * 2.0f - style.ItemSpacing.x -
                                 ImGui::CalcTextSize("M").x;
        ImGui::SetNextWindowSize(ImVec2(width, 0.0f), ImGuiCond_Always);
        ImGui::SetNextWindowBgAlpha(1.0f);
        ImGui::PushStyleVar(ImGuiStyleVar_Alpha, eased);
        ImGui::PushStyleVar(ImGuiStyleVar_WindowRounding, activeTheme().rounding + 2.0f);
        ImGui::PushStyleColor(ImGuiCol_WindowBg, ImVec4(p.surfaceRaised.x, p.surfaceRaised.y,
                                                       p.surfaceRaised.z, 1.0f));
        const bool visible = ImGui::Begin("##toast", nullptr,
                                          ImGuiWindowFlags_NoDecoration |
                                              ImGuiWindowFlags_NoMove |
                                              ImGuiWindowFlags_NoSavedSettings |
                                              ImGuiWindowFlags_NoScrollbar |
                                              ImGuiWindowFlags_NoScrollWithMouse |
                                              ImGuiWindowFlags_NoFocusOnAppearing |
                                              ImGuiWindowFlags_NoNav |
                                              ImGuiWindowFlags_AlwaysAutoResize);
        float height = 0.0f;
        bool hovered = false;
        if (visible) {
            ImGui::TextColored(statusColor(toast.kind), "%s", kindGlyph(toast.kind));
            ImGui::SameLine(0.0f, 6.0f);
            // Wrapped at a concrete pixel width, not the content region: in an
            // auto-resizing window the latter is the window's own width and is
            // not yet settled on the frame the text is laid out.
            ImGui::PushTextWrapPos(ImGui::GetCursorPosX() + innerWidth);
            ImGui::TextUnformatted(toast.text.c_str());
            ImGui::PopTextWrapPos();
            height = ImGui::GetWindowHeight();
            // NoInputs is not set on the window, so this reports a real hover.
            hovered = ImGui::IsWindowHovered(ImGuiHoveredFlags_AllowWhenBlockedByPopup);
        }
        ImGui::PopStyleColor();
        ImGui::PopStyleVar(2);
        ImGui::End();

        // Hovering holds it open. Checked after the text, and it revives a
        // toast that was already on its way out.
        if (hovered) {
            toast.retiring = false;
            toast.age = std::min(toast.age, kHoldSeconds);
        }
        if (height > 0.0f) {
            g_stackHeight += height + style.ItemSpacing.y;
        }
    }

    // Retire the finished ones from the back, so the queue stays dense and the
    // serial numbers keep climbing.
    while (!toasts.empty() && toasts.front().retiring &&
           toasts.front().age - kHoldSeconds >= kFadeSeconds) {
        toasts.pop_front();
    }
}

} // namespace zephyr::ui
