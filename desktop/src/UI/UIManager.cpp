#include "UI/UIManager.hpp"

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <string_view>

// windows.h is unavoidable — shellapi.h needs its types and will not compile
// standalone. The macros are the hazard, not the header: WIN32_LEAN_AND_MEAN
// drops the Winsock/GDI/directx declarations this file has no use for, and
// NOMIN_MAX is required because windows.h otherwise defines min/max as macros,
// which breaks every std::max/std::min in the file including the ones this
// translation unit already used before the include existed.
#ifndef NOMINMAX
#define NOMINMAX
#endif
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>
#include <shellapi.h>
// The renderer is D3D11 through DXGI. Both are system DLLs on Windows 10 and
// Server 2016+ -- nothing here is redistributed with the app.
#include <d3d11.h>
#include <dxgi.h>
// GLFW supplies only the window and the input now, so the native handle has to
// be exposed to create the swap chain for it.
#define GLFW_EXPOSE_NATIVE_WIN32
#include <GLFW/glfw3native.h>

#include <GLFW/glfw3.h>
#include <imgui.h>
#include <imgui_impl_dx11.h>
#include <imgui_impl_glfw.h>

#include "Commands/CommandRegistry.hpp"
#include "Bot/BanwaveConnectionManager.hpp"
#include "Bot/BotManager.hpp"
#include "Bot/TelemetryCollector.hpp"
#include "Core/Application.hpp"
#include "Core/DiscordConstants.hpp"
#include "Core/LicenseEndpoint.hpp"
#include "Core/Logger.hpp"
#include "Core/SecurityIntegrity.hpp"
#include "Core/Update.hpp"
#include "Core/Version.hpp"
#include "UI/Panels/BotDetailPanel.hpp"
#include "UI/Panels/BotsPanel.hpp"
#include "UI/Panels/FleetPanel.hpp"
#include "UI/Panels/ConsolePanel.hpp"
#include "UI/Panels/ItemPanel.hpp"
#include "UI/Panels/PlayerPanel.hpp"
#include "UI/Panels/ProxyPanel.hpp"
#include "UI/Panels/ScriptPanel.hpp"
#include "UI/Panels/BotStatusText.hpp"
#include "UI/Panels/WorldPage.hpp"
#include "UI/Components/ThemeSelector.hpp"
#include "UI/FramePacing.hpp"
#include "UI/LicenseDialog.hpp"
#include "UI/Login/WebView2Runtime.hpp"
#include "UI/UIAnim.hpp"
#include "UI/UIFonts.hpp"
#include "UI/UIIcons.hpp"
#include "UI/UINotify.hpp"
#include "UI/UITheme.hpp"
#include "UI/UIWidgets.hpp"

using zephyr::core::Error;
using zephyr::core::ErrorCode;
using zephyr::core::Status;

namespace zephyr::ui {

namespace {

constexpr const char* kSubsystem = "ui";

/// Theme token as an ImVec4, so the title bar's hand-drawn fills read like the
/// rest of the theme code instead of raw float4 indices.
ImVec4 rgba(const ImVec4& color, float alpha = 1.0f) {
    return ImVec4(color.x, color.y, color.z, alpha);
}

/// The window opens at this size in logical points, and is centred in the
/// monitor's work area.
///
/// 1120x720 is the size at which every page still fits its content: the bot
/// table, the world map plus inspector, and the settings form all read without
/// a horizontal scrollbar. Before this the window was 80% of the whole screen,
/// which on a 1080p monitor is full height plus a taskbar — the application
/// looked like it was taking the machine rather than running on it.
constexpr int kDefaultWindowWidth = 1120;
constexpr int kDefaultWindowHeight = 720;

/// Never larger than this fraction of the work area, so the desktop is always
/// visible behind the window.
constexpr float kMaxWorkAreaFraction = 0.78f;
/// Below these the layouts stop working: a two column split and a table with
/// seven fixed columns need somewhere to put them.
constexpr int kMinWindowWidth = 720;
constexpr int kMinWindowHeight = 480;
/// The gate is a small fixed dialog: one card, centred, with no resize grips.
/// Sized to the card (400x250 logical) plus the title bar, the padding and the
/// server line under the form.
constexpr int kGateWindowWidth = 460;
constexpr int kGateWindowHeight = 360;
/// Where the license server lives when nothing is configured. It is not a
/// setting: the compiled-in endpoint is obfuscated in Core/LicenseEndpoint.cpp
/// so it does not appear in `strings`, and an override lives in the secret
/// store, not in the settings file the user edits.

} // namespace

void PanelContext::runCommand(const std::string& line) {
    if (commands == nullptr) {
        return;
    }
    const commands::CommandResult result = commands->execute(line);
    if (!result.ok) {
        notify(result.output, StatusKind::Error);
    } else if (!result.output.empty()) {
        notify(result.output, StatusKind::Neutral);
    }
}

UIManager::UIManager() = default;

UIManager::~UIManager() { shutdown(); }

Status UIManager::initialize(core::Application& application) {
    application_ = &application;
    context_.app = &application.context();
    context_.application = &application;

    if (!glfwInit()) {
        return Error(ErrorCode::SOCKET_CREATE_FAILED, "GLFW could not be initialised");
    }
    // No graphics API for GLFW: it is asked for a window and an input queue and
    // nothing else. This is also what stops GLFW initialising WGL, the only thing
    // in the process that would load opengl32.dll at runtime
    // (third_party/glfw/src/win32_window.c:1502 guards it on the client API).
    // The renderer is D3D11; see createRenderer().
    glfwWindowHint(GLFW_CLIENT_API, GLFW_NO_API);
    glfwWindowHint(GLFW_VISIBLE, GLFW_TRUE);
    glfwWindowHint(GLFW_DECORATED, GLFW_FALSE);
    glfwWindowHint(GLFW_RESIZABLE, GLFW_FALSE);
    glfwWindowHint(GLFW_MAXIMIZED, GLFW_FALSE);

    buildTitle();
    // The working size: placed and sized from the monitor's *work area*, not its
    // size. A taskbar or a dock is part of the screen but not of the space an
    // application may use, and taking 80% of the screen meant 80% plus a
    // taskbar. Centring in the work area also means the window is in the same
    // place on every launch, which is most of what "feels like an application"
    // is.
    int workingWidth = kDefaultWindowWidth;
    int workingHeight = kDefaultWindowHeight;
    // The gate is scaled with the display, like the card it holds, so the dialog
    // does not arrive too small on a HiDPI screen.
    float gateScale = 1.0f;
    if (GLFWmonitor* monitor = glfwGetPrimaryMonitor(); monitor != nullptr) {
        int workX = 0;
        int workY = 0;
        int workWidth = 0;
        int workHeight = 0;
        glfwGetMonitorWorkarea(monitor, &workX, &workY, &workWidth, &workHeight);
        if (workWidth > 0 && workHeight > 0) {
            const int maxWidth = static_cast<int>(static_cast<float>(workWidth) * kMaxWorkAreaFraction);
            const int maxHeight =
                static_cast<int>(static_cast<float>(workHeight) * kMaxWorkAreaFraction);
            workingWidth = std::clamp(std::min(kDefaultWindowWidth, maxWidth), kMinWindowWidth,
                                      1920);
            workingHeight = std::clamp(std::min(kDefaultWindowHeight, maxHeight),
                                       kMinWindowHeight, 1200);
        }
        float scaleX = 1.0f;
        float scaleY = 1.0f;
        glfwGetMonitorContentScale(monitor, &scaleX, &scaleY);
        if (scaleX > 0.0f) {
            gateScale = scaleX;
        }
    }
    workingWidth_ = workingWidth;
    workingHeight_ = workingHeight;

    // The app refuses to show anything until a license verifies, and the gate is
    // a small dialog. The window opens at the size its first screen needs.
    const bool initiallySignedIn =
        context_.app != nullptr && context_.app->license.isActive();
    gatedLayout_ = !initiallySignedIn;

    const int gateWidth = static_cast<int>(static_cast<float>(kGateWindowWidth) * gateScale);
    const int gateHeight = static_cast<int>(static_cast<float>(kGateWindowHeight) * gateScale);
    const int initialWidth = gatedLayout_ ? gateWidth : workingWidth_;
    const int initialHeight = gatedLayout_ ? gateHeight : workingHeight_;
    int windowX = 0;
    int windowY = 0;
    centerOnWorkArea(initialWidth, initialHeight, windowX, windowY);

    window_ = glfwCreateWindow(initialWidth, initialHeight, title_.c_str(), nullptr, nullptr);
    if (window_ == nullptr) {
        return Error(ErrorCode::SOCKET_CREATE_FAILED, "cannot create the application window");
    }
    glfwSetWindowPos(window_, windowX, windowY);

    // File drops from Explorer. The ImGui GLFW backend deliberately avoids the
    // window user pointer (its own source says so: "this is a single and shared
    // resource"), so it is free for the app. GLFW runs this on the pollEvents
    // thread, which is this one, so the list needs no lock.
    glfwSetWindowUserPointer(window_, this);
    glfwSetDropCallback(window_, [](GLFWwindow* window, int count, const char** paths) {
        auto* self = static_cast<UIManager*>(glfwGetWindowUserPointer(window));
        if (self == nullptr || paths == nullptr) {
            return;
        }
        for (int i = 0; i < count; ++i) {
            if (paths[i] != nullptr && paths[i][0] != '\0') {
                self->droppedFiles_.emplace_back(paths[i]);
            }
        }
    });

    // The renderer presents into the window, so it cannot exist before it.
    const Status renderer = createRenderer();
    if (!renderer.isOk()) {
        return renderer;
    }
    // The product mark is uploaded into the freshly created device. A missing or
    // undecodable logo is not fatal: the brand falls back to the glyph.
    brandLogo_.init(d3dDevice_, L"LOGO_ZEPHYR_PNG");
    proxyFlags_.init(d3dDevice_, L"PROXY_FLAGS_PNG");

    IMGUI_CHECKVERSION();
    imguiContext_ = ImGui::CreateContext();
    ImGui::SetCurrentContext(imguiContext_);
    ImGuiIO& io = ImGui::GetIO();
    // Keep the host fixed in the main viewport. The Console can request a
    // separate platform window while the main navigation stays in place.
    io.ConfigFlags &= ~ImGuiConfigFlags_DockingEnable;
    io.ConfigFlags |= ImGuiConfigFlags_NavEnableKeyboard | ImGuiConfigFlags_ViewportsEnable;
    io.IniFilename = nullptr;
    io.ConfigWindowsMoveFromTitleBarOnly = true;

    ImGui_ImplGlfw_InitForOther(window_, true);
    ImGui_ImplDX11_Init(d3dDevice_, d3dContext_);

    updateDpi();
    if (context_.app != nullptr) {
        addFontSearchRoot(context_.app->storage.root() + "/assets/fonts");
    }
    refreshTheme();

    bots_ = std::make_unique<BotsPanel>();
    fleet_ = std::make_unique<FleetPanel>();
    botDetail_ = std::make_unique<BotDetailPanel>();
    proxy_ = std::make_unique<ProxyPanel>();
    world_ = std::make_unique<WorldPage>();
    players_ = std::make_unique<PlayerPanel>();
    items_ = std::make_unique<ItemPanel>();
    scripts_ = std::make_unique<ScriptPanel>();
    console_ = std::make_unique<ConsolePanel>();
    licenseDialog_ = std::make_unique<LicenseDialog>();
    // The sprite cache uploads through the same device the renderer draws with,
    // and it is emptied before that device is released.
    atlas_.setDevice(d3dDevice_);
    context_.atlas = &atlas_;
    syncAssetRoot();

    licenseService_ = std::make_shared<net::LicenseService>(
        context_.app->license, context_.app->secrets, context_.app->http,
        core::defaultLicenseServer());
    syncLicenseServer();

    // The login controller owns the async exchange; the view reads the state it
    // writes. The controller is bound to the state before the server URL is
    // pushed so the footer and the error details see it.
    loginController_.initialize(licenseService_, &context_.app->tasks);
    loginController_.bindState(loginState_);
    loginController_.setServerUrl(licenseServerUrl());

    // Application::startup already verified whatever envelope was in the store,
    // so the gate only reads the state the rest of the app sees. It does not
    // restore anything itself: two code paths restoring independently is how a
    // headless run and a windowed run end up disagreeing.
    signedIn_ = context_.app->license.isActive();
    if (signedIn_) {
        const net::LicenseState active = licenseService_->describeActive();
        loginState_.phase = login::LoginPhase::Success;
        loginState_.signedIn = true;
        loginState_.server = login::ServerStatus::Online;
        loginState_.licensee = active.licensee;
        loginState_.edition = active.edition;
        loginState_.maxBots = active.maxBots;
        loginState_.nextHeartbeatSeconds = active.nextHeartbeatSeconds;
        loginState_.offlineGrace = active.offlineGrace;
    } else {
        // A code is on this PC but nothing is active: the license lapsed (or was
        // revoked). The gate offers "Extend with a key" next to Activate, because
        // a returning user almost always needs to add days, not re-enter a code.
        loginState_.expiredPrior = licenseService_->hasLapsedStoredCode();
    }

    LUM_INFO(kSubsystem, "UI initialised (%d pages, theme '%s', fonts from %s)", pageCount(),
             themePresetName(activeTheme().preset),
             resolvedFontDirectory().empty() ? "engine default" : resolvedFontDirectory().c_str());
    // A capability, not a preference: the Google sign-in pane needs a WebView2
    // Runtime, and a rented Windows Server is exactly the machine that does not
    // have one. Reported here so the state is visible before anyone presses the
    // button, and so a support report says which of the two it is without a
    // screenshot of the failure.
    const std::string webView2 = webView2RuntimeVersion();
    LUM_INFO(kSubsystem, "WebView2 runtime: %s",
             webView2.empty() ? "not installed (Google sign-in will offer to install it)"
                              : webView2.c_str());
    return Status::ok();
}

void UIManager::syncLicenseServer() {
    if (context_.app == nullptr) {
        return;
    }
    // The endpoint is the compiled-in default unless the secret store holds an
    // override. It is deliberately not a setting: the settings file beside the
    // executable belongs to the user, and the licence server does not.
    const std::string configured = core::licenseServerUrl(context_.app->secrets);
    licenseService_->setBaseUrl(configured.empty() ? core::defaultLicenseServer() : configured);
    loginController_.setServerUrl(licenseServerUrl());
}

std::string UIManager::licenseServerUrl() const {
    if (licenseService_ == nullptr) {
        return core::defaultLicenseServer();
    }
    return licenseService_->baseUrl();
}

void UIManager::syncAssetRoot() {
    if (context_.app == nullptr) {
        return;
    }
    const game::AssetProbe& assets = context_.app->assets;
    // An unusable root still gets set, so the cache reports the same failing
    // path the World tab does instead of quietly looking somewhere else.
    atlas_.setAssetRoot(assets.root);
    // 512 entries is several screens of unique sprites. The old default of 24
    // was smaller than one screen, so the LRU evicted sprites the very next
    // frame -- each evicted sprite re-queued, drew as a placeholder while it
    // decoded, then vanished again: the world visibly blinked.
    const int64_t capacity = context_.app->config.getInt("assets.atlas_cache_size", 512);
    atlas_.setCapacity(capacity < 4 ? 4 : static_cast<size_t>(capacity));
    if (assets.root.empty()) {
        LUM_WARN(kSubsystem, "renderer has no asset root; every tile falls back to an id block");
    } else {
        LUM_INFO(kSubsystem, "renderer asset root: %s (%zu atlas file(s) discovered)",
                 assets.root.c_str(), assets.atlasCount);
    }
}

void UIManager::buildTitle() {
#ifdef NDEBUG
    // Release builds carry the real version number; the owner bumps it at each
    // release (0.1.0, 1.0.1, 1.0.2, …) and ships only this build.
    title_ = std::string(ZEPHYR_DISPLAY_NAME) + " by Arvy v " ZEPHYR_VERSION_STRING;
#else
    // Debug builds are never distributed; they label themselves as debug so a
    // debug window can never be mistaken for a release artifact.
    title_ = std::string(ZEPHYR_DISPLAY_NAME) + " by Arvy DEBUG VERSION";
#endif
}

void UIManager::centerOnWorkArea(int width, int height, int& x, int& y) const {
    x = 0;
    y = 0;
    if (GLFWmonitor* monitor = glfwGetPrimaryMonitor(); monitor != nullptr) {
        int workX = 0;
        int workY = 0;
        int workWidth = 0;
        int workHeight = 0;
        glfwGetMonitorWorkarea(monitor, &workX, &workY, &workWidth, &workHeight);
        if (workWidth > 0 && workHeight > 0) {
            x = workX + (workWidth - width) / 2;
            y = workY + (workHeight - height) / 2;
        }
    }
}

void UIManager::setGatedLayout(bool gated) {
    if (window_ == nullptr || gated == gatedLayout_) {
        return;
    }
    gatedLayout_ = gated;
    const float scale = dpiScale_ > 0.0f ? dpiScale_ : 1.0f;
    int width = 0;
    int height = 0;
    if (gated) {
        width = static_cast<int>(static_cast<float>(kGateWindowWidth) * scale);
        height = static_cast<int>(static_cast<float>(kGateWindowHeight) * scale);
    } else {
        width = workingWidth_;
        height = workingHeight_;
    }
    int x = 0;
    int y = 0;
    centerOnWorkArea(width, height, x, y);
    glfwSetWindowSize(window_, width, height);
    glfwSetWindowPos(window_, x, y);
}

void UIManager::fitGateToCard() {
    if (window_ == nullptr || !gatedLayout_) {
        return;
    }
    const int required = static_cast<int>(std::ceil(loginView_.requiredHeight()));
    if (required <= 0) {
        return;
    }
    int width = 0;
    int height = 0;
    glfwGetWindowSize(window_, &width, &height);
    if (required <= height) {
        return;
    }
    int target = required;
    if (GLFWmonitor* monitor = glfwGetPrimaryMonitor(); monitor != nullptr) {
        int workX = 0;
        int workY = 0;
        int workWidth = 0;
        int workHeight = 0;
        glfwGetMonitorWorkarea(monitor, &workX, &workY, &workWidth, &workHeight);
        if (workHeight > 0) {
            // The work area already excludes the taskbar; leaving a tenth of it
            // keeps the gate reading as a dialog rather than a full-height pane.
            target = std::min(target, static_cast<int>(static_cast<float>(workHeight) * 0.9f));
        }
    }
    if (target <= height) {
        return;
    }
    int x = 0;
    int y = 0;
    centerOnWorkArea(width, target, x, y);
    // Limits first: the old min == max would otherwise clamp the new size back.
    glfwSetWindowSize(window_, width, target);
    glfwSetWindowPos(window_, x, y);
}

void UIManager::drawTitleBar() {
    if (window_ == nullptr) {
        return;
    }
    const ThemePalette& p = zephyr::ui::activeTheme().palette;
    const float height = ImGui::GetFrameHeight();

    ImGui::PushID("titlebar");
    ImGui::BeginChild("##titlebar", ImVec2(0.0f, height), ImGuiChildFlags_None,
                      ImGuiWindowFlags_NoBackground | ImGuiWindowFlags_NoScrollbar |
                          ImGuiWindowFlags_NoScrollWithMouse);

    const ImVec2 barPos = ImGui::GetWindowPos();
    const ImVec2 barSize = ImGui::GetWindowSize();
    const float buttonWidth = barSize.y;
    constexpr int buttonCount = 2;
    // The same right inset the page header uses, so the window controls and the
    // header's bot pill sit on one vertical line on every tab.
    const float rightInset = space(2);
    const float buttonsWidth =
        buttonWidth * static_cast<float>(buttonCount) + rightInset;
    ImDrawList* draw = ImGui::GetWindowDrawList();

    // Dragging the title bar moves the fixed-size window.
    ImGui::SetCursorScreenPos(barPos);
    ImGui::InvisibleButton("##drag", ImVec2(std::max(1.0f, barSize.x - buttonsWidth), barSize.y));
    if (ImGui::IsItemActive() && ImGui::IsMouseDragging(ImGuiMouseButton_Left)) {
        // Move by the cursor's movement in *screen* space. ImGui's MouseDelta is
        // content-area-relative, so once glfwSetWindowPos moves the window under
        // a stationary cursor that delta flips sign and the window snaps back:
        // it jitters instead of tracking. Rebuilding the absolute cursor position
        // from the window origin every frame cancels the self-motion out, so only
        // real hand movement moves the window.
        double cursorX = 0.0;
        double cursorY = 0.0;
        glfwGetCursorPos(window_, &cursorX, &cursorY);
        int windowX = 0;
        int windowY = 0;
        glfwGetWindowPos(window_, &windowX, &windowY);
        const double screenX = static_cast<double>(windowX) + cursorX;
        const double screenY = static_cast<double>(windowY) + cursorY;
        if (dragAnchorValid_) {
            const int moveX = static_cast<int>(std::lround(screenX - dragAnchorScreenX_));
            const int moveY = static_cast<int>(std::lround(screenY - dragAnchorScreenY_));
            if (moveX != 0 || moveY != 0) {
                glfwSetWindowPos(window_, windowX + moveX, windowY + moveY);
            }
        }
        dragAnchorScreenX_ = screenX;
        dragAnchorScreenY_ = screenY;
        dragAnchorValid_ = true;
    } else {
        dragAnchorValid_ = false;
    }

    if (!gatedLayout_) {
        const float textSize = ImGui::GetFontSize();
        const float textY = barPos.y + (barSize.y - textSize) * 0.5f;
        float textX = barPos.x + rightInset;
        draw->PushClipRect(barPos, ImVec2(barPos.x + barSize.x - buttonsWidth, barPos.y + barSize.y), true);
        if (brandLogo_.texture() != ImTextureID_Invalid) {
            const ImVec2 markPos(textX, textY);
            draw->AddImage(ImTextureRef(brandLogo_.texture()), markPos,
                           ImVec2(markPos.x + textSize, markPos.y + textSize));
            textX += textSize + space(2);
        }
        draw->AddText(ImVec2(textX, textY), ImGui::GetColorU32(rgba(p.textPrimary)), ZEPHYR_DISPLAY_NAME);
        textX += ImGui::CalcTextSize(ZEPHYR_DISPLAY_NAME).x + space(3);
#ifdef NDEBUG
        constexpr const char* buildLabel = "v" ZEPHYR_VERSION_STRING;
#else
        constexpr const char* buildLabel = "Debug";
#endif
        const float labelSize = textSize * 0.85f;
        const ImVec2 badgeMin(textX, textY);
        const ImVec2 badgeMax(textX + ImGui::CalcTextSize(buildLabel).x * 0.85f + space(3),
                              textY + textSize);
        draw->AddRectFilled(badgeMin, badgeMax, ImGui::GetColorU32(rgba(p.surfaceOverlay)),
                            ImGui::GetStyle().FrameRounding);
        draw->AddText(ImGui::GetFont(), labelSize,
                      ImVec2(textX + space(1) * 1.5f, textY + (textSize - labelSize) * 0.5f),
                      ImGui::GetColorU32(rgba(p.textMuted)), buildLabel);
        draw->PopClipRect();
    }

    float x = barPos.x + barSize.x - buttonsWidth;


    // Minimise.
    {
        ImGui::SetCursorScreenPos(ImVec2(x, barPos.y));
        const bool pressed = ImGui::InvisibleButton("##minimize", ImVec2(buttonWidth, barSize.y),
                                                    ImGuiButtonFlags_EnableNav);
        const bool hovered = ImGui::IsItemHovered();
        if (hovered) {
            draw->AddRectFilled(ImVec2(x, barPos.y), ImVec2(x + buttonWidth, barPos.y + barSize.y),
                                ImGui::ColorConvertFloat4ToU32(rgba(p.surfaceHover)));
        }
        const ImVec2 glyphSize = ImGui::CalcTextSize(icon::WindowMinimize);
        draw->AddText(ImVec2(x + (buttonWidth - glyphSize.x) * 0.5f,
                             barPos.y + (barSize.y - glyphSize.y) * 0.5f),
                      ImGui::ColorConvertFloat4ToU32(hovered ? rgba(p.textPrimary) : rgba(p.textMuted)),
                      icon::WindowMinimize);
        ImGui::SetItemTooltip("Minimize window");
        if (pressed) {
            glfwIconifyWindow(window_);
        }
        x += buttonWidth;
    }

    // Close. Its hover is the danger colour, so the one destructive button is
    // the only red thing on the bar.
    {
        ImGui::SetCursorScreenPos(ImVec2(x, barPos.y));
        const bool pressed = ImGui::InvisibleButton("##close", ImVec2(buttonWidth, barSize.y),
                                                    ImGuiButtonFlags_EnableNav);
        const bool hovered = ImGui::IsItemHovered();
        if (hovered) {
            draw->AddRectFilled(ImVec2(x, barPos.y), ImVec2(x + buttonWidth, barPos.y + barSize.y),
                                ImGui::ColorConvertFloat4ToU32(rgba(p.surfaceHover)));
        }
        const ImVec2 glyphSize = ImGui::CalcTextSize(icon::Error);
        draw->AddText(ImVec2(x + (buttonWidth - glyphSize.x) * 0.5f,
                             barPos.y + (barSize.y - glyphSize.y) * 0.5f),
                      ImGui::ColorConvertFloat4ToU32(hovered ? rgba(p.error) : rgba(p.textMuted)),
                      icon::Error);
        ImGui::SetItemTooltip("Close window");
        if (pressed) {
            windowShouldClose_ = true;
            glfwSetWindowShouldClose(window_, GLFW_TRUE);
        }
    }

    ImGui::EndChild();
    ImGui::PopID();
}
bool UIManager::animationEnabled() const {
    return context_.app == nullptr || context_.app->config.getBool("appearance.animate", true);
}

void UIManager::updateDpi() {
    if (window_ == nullptr) {
        return;
    }
    float windowScale = 1.0f;
    float framebufferScale = 1.0f;
    glfwGetWindowContentScale(window_, &windowScale, &framebufferScale);
    const float scale = windowScale > 0.0f ? windowScale : 1.0f;
    if (std::fabs(scale - dpiScale_) > 0.01f) {
        dpiScale_ = scale;
        refreshTheme();
    }
}

void UIManager::refreshTheme() {
    if (imguiContext_ == nullptr) {
        return;
    }

    // Read the theme preset from the settings file. An unknown or out-of-range
    // value falls back to Dark rather than to "no theme": the presets are
    // fixed, so a value that names a seventh theme is a stale config, not a
    // request for something that does not exist.
    ThemePreset preset = kDefaultThemePreset;
    const core::Config* config = context_.app != nullptr ? &context_.app->config : nullptr;
    if (config != nullptr) {
        const int64_t stored = config->getInt("appearance.theme_preset",
                                              static_cast<int>(kDefaultThemePreset));
        if (stored >= 0 && stored < kThemePresetCount) {
            preset = static_cast<ThemePreset>(static_cast<int>(stored));
        } else {
            LUM_WARN(kSubsystem, "unknown theme preset %lld; using Dark",
                     static_cast<long long>(stored));
        }
    }

    // The layout tokens are the same for every preset, so they come from the
    // settings file and the preset only decides the colours.
    Theme theme;
    theme.preset = preset;
    theme.fontScale = 1.0f;
    theme.dpiScale = dpiScale_;
    if (config != nullptr) {
        // ui_scale is the user's own multiplier on the whole interface, and
        // font_scale the multiplier on the type alone. Both are applied to the
        // theme's metrics, so 1.0 means "exactly as designed".
        const float uiScale = static_cast<float>(config->getDouble("appearance.ui_scale", 1.0));
        const float scale = uiScale > 0.0f ? uiScale : 1.0f;
        theme.fontScale = static_cast<float>(config->getDouble("appearance.font_scale", 1.0)) * scale;
        theme.windowPadding *= scale;
        theme.itemSpacing *= scale;
        theme.framePadding *= scale;
        theme.scrollbarSize *= scale;
        theme.rounding = std::clamp(
            static_cast<float>(config->getDouble("appearance.rounding", 4.0)), 0.0f, 4.0f);
        theme.compactRows = config->getBool("appearance.compact_rows", true);
    }

    // Font reload if scale changed.
    if (std::fabs(theme.fontScale - fontScale_) > 0.001f) {
        fontScale_ = theme.fontScale;
        std::vector<std::string> roots;
        if (context_.app != nullptr) {
            roots.push_back(context_.app->storage.root() + "/assets/fonts");
        }
        const bool loaded = loadFonts(roots, fontScale_);
        if (!loaded) {
            LUM_WARN(kSubsystem, "no bundled fonts found, using the engine default face");
        }
    }

    applyTheme(theme);
    if (window_ != nullptr) {
        buildTitle();
        glfwSetWindowTitle(window_, title_.c_str());
    }
}

/// Switch the active theme preset and persist the selection in the config file.
///
/// Apply the style at the start of the next frame, when no widgets have
/// temporary style overrides on the ImGui stacks.
void UIManager::setThemePreset(ThemePreset preset) {
    const int value = static_cast<int>(preset);
    if (value < 0 || value >= kThemePresetCount) {
        return;
    }
    // The config lives on the AppContext, not on Application: the context is
    // the aggregate the UI reads, and the settings file is one of its members.
    core::AppContext* app = context_.app;
    if (app != nullptr) {
        app->config.setInt("appearance.theme_preset", value);
        const Status saved = app->config.save(app->configPath());
        if (!saved) {
            LUM_WARN(kSubsystem, "failed to save theme preset: %s",
                     saved.error().toString().c_str());
        }
    }
    pendingThemePreset_ = preset;
}

void UIManager::applyPendingTheme() {
    if (!pendingThemePreset_) return;

    Theme theme = activeTheme();
    theme.preset = *pendingThemePreset_;
    pendingThemePreset_.reset();
    applyTheme(theme);
}

Status UIManager::createCommandRegistry() {
    commands_ = std::make_unique<commands::CommandRegistry>(context_.app);
    commands_->registerBuiltins();
    context_.commands = commands_.get();
    return Status::ok();
}

Status UIManager::createRenderer() {
    // Hardware first, then WARP explicitly, because this is not a "nice to have"
    // fallback: the machine it has to work on is a VPS with no GPU at all, where
    // a hardware request fails rather than degrading. WARP is Microsoft's software
    // rasterizer and ships with Windows 8 and Server 2012 and later, so it is
    // present exactly where a GPU is not. The documentation forbids asking for
    // WARP when hardware exists, which is why it is the second attempt.
    //
    // No D3D11_CREATE_DEVICE_DEBUG: that flag needs the optional Graphics Tools
    // feature, and without it device creation fails outright -- a Debug build that
    // only runs on machines with the SDK debug layer would be worse than no
    // debug layer at all.
    const D3D_FEATURE_LEVEL levels[] = {D3D_FEATURE_LEVEL_11_1, D3D_FEATURE_LEVEL_11_0,
                                        D3D_FEATURE_LEVEL_10_0};
    constexpr UINT kLevelCount = static_cast<UINT>(std::size(levels));

    const auto attempt = [this](D3D_DRIVER_TYPE driver, const D3D_FEATURE_LEVEL* list,
                                UINT count) {
        D3D_FEATURE_LEVEL reached = {};
        return D3D11CreateDevice(nullptr, driver, nullptr, 0, list, count, D3D11_SDK_VERSION,
                                 &d3dDevice_, &reached, &d3dContext_);
    };

    HRESULT result = attempt(D3D_DRIVER_TYPE_HARDWARE, levels, kLevelCount);
    if (result == E_INVALIDARG) {
        // A pre-11.1 runtime does not understand D3D_FEATURE_LEVEL_11_1 and refuses
        // the whole array rather than skipping the one entry.
        result = attempt(D3D_DRIVER_TYPE_HARDWARE, levels + 1, kLevelCount - 1);
    }
    if (FAILED(result)) {
        releaseRenderer();
        LUM_INFO(kSubsystem, "no hardware D3D11 device (0x%08lX); falling back to WARP",
                 static_cast<unsigned long>(result));
        result = attempt(D3D_DRIVER_TYPE_WARP, levels, kLevelCount);
        if (result == E_INVALIDARG) {
            result = attempt(D3D_DRIVER_TYPE_WARP, levels + 1, kLevelCount - 1);
        }
    }
    if (FAILED(result) || d3dDevice_ == nullptr || d3dContext_ == nullptr) {
        releaseRenderer();
        return Error(ErrorCode::SOCKET_CREATE_FAILED,
                     "no D3D11 device could be created, hardware or WARP");
    }

    const HWND handle = glfwGetWin32Window(window_);
    if (handle == nullptr) {
        releaseRenderer();
        return Error(ErrorCode::SOCKET_CREATE_FAILED, "the window has no native handle");
    }

    // The swap chain is made by the factory the device came from, so the two
    // cannot end up on different adapters.
    IDXGIDevice* dxgiDevice = nullptr;
    IDXGIAdapter* adapter = nullptr;
    IDXGIFactory* factory = nullptr;
    if (FAILED(d3dDevice_->QueryInterface(IID_PPV_ARGS(&dxgiDevice))) || dxgiDevice == nullptr ||
        FAILED(dxgiDevice->GetAdapter(&adapter)) || adapter == nullptr ||
        FAILED(adapter->GetParent(IID_PPV_ARGS(&factory))) || factory == nullptr) {
        if (factory != nullptr) {
            factory->Release();
        }
        if (adapter != nullptr) {
            adapter->Release();
        }
        if (dxgiDevice != nullptr) {
            dxgiDevice->Release();
        }
        releaseRenderer();
        return Error(ErrorCode::SOCKET_CREATE_FAILED, "the DXGI factory could not be reached");
    }

    int width = 0;
    int height = 0;
    glfwGetFramebufferSize(window_, &width, &height);

    DXGI_SWAP_CHAIN_DESC description = {};
    description.BufferCount = 2;
    description.BufferDesc.Width = static_cast<UINT>(std::max(1, width));
    description.BufferDesc.Height = static_cast<UINT>(std::max(1, height));
    description.BufferDesc.Format = DXGI_FORMAT_R8G8B8A8_UNORM;
    description.BufferUsage = DXGI_USAGE_RENDER_TARGET_OUTPUT;
    description.OutputWindow = handle;
    description.SampleDesc.Count = 1;
    description.Windowed = TRUE;
    description.SwapEffect = DXGI_SWAP_EFFECT_DISCARD;

    const HRESULT created = factory->CreateSwapChain(d3dDevice_, &description, &swapChain_);
    // DXGI handles Alt+Enter independently of GLFW's window styles.
    const HRESULT associated = SUCCEEDED(created)
        ? factory->MakeWindowAssociation(handle, DXGI_MWA_NO_ALT_ENTER) : S_OK;
    factory->Release();
    adapter->Release();
    dxgiDevice->Release();
    if (FAILED(created) || swapChain_ == nullptr) {
        releaseRenderer();
        return Error(ErrorCode::SOCKET_CREATE_FAILED, "the swap chain could not be created");
    }
    if (FAILED(associated)) {
        releaseRenderer();
        return Error(ErrorCode::SOCKET_CREATE_FAILED, "could not disable fullscreen");
    }

    if (!resizeBackBuffer()) {
        releaseRenderer();
        return Error(ErrorCode::SOCKET_CREATE_FAILED, "the render target could not be created");
    }
    LUM_INFO(kSubsystem, "renderer ready (D3D11, %dx%d)", static_cast<int>(backBufferWidth_),
             static_cast<int>(backBufferHeight_));
    return Status::ok();
}

bool UIManager::resizeBackBuffer() {
    if (swapChain_ == nullptr || d3dDevice_ == nullptr) {
        return false;
    }
    int width = 0;
    int height = 0;
    glfwGetFramebufferSize(window_, &width, &height);
    // A minimised window has no client area, and ResizeBuffers refuses a zero
    // dimension. Returning false also skips the present, which is correct: there
    // is nothing to present to.
    if (width <= 0 || height <= 0) {
        return false;
    }
    if (renderTarget_ != nullptr && backBufferWidth_ == static_cast<unsigned>(width) &&
        backBufferHeight_ == static_cast<unsigned>(height)) {
        return true;
    }

    if (renderTarget_ != nullptr) {
        // Every reference to the back buffer has to be gone before it can be
        // resized, and the render target is the only one we hold.
        renderTarget_->Release();
        renderTarget_ = nullptr;
        if (FAILED(swapChain_->ResizeBuffers(0, static_cast<UINT>(width),
                                             static_cast<UINT>(height), DXGI_FORMAT_UNKNOWN, 0))) {
            return false;
        }
        // Logged because a failed resize is invisible from outside: the frame is
        // simply dropped, so the window would freeze while the app still reports
        // itself healthy. This is the line that tells the two apart on a VPS.
        LUM_INFO(kSubsystem, "back buffer resized to %dx%d", width, height);
    }

    ID3D11Texture2D* backBuffer = nullptr;
    if (FAILED(swapChain_->GetBuffer(0, IID_PPV_ARGS(&backBuffer))) || backBuffer == nullptr) {
        return false;
    }
    const HRESULT created = d3dDevice_->CreateRenderTargetView(backBuffer, nullptr, &renderTarget_);
    backBuffer->Release();
    if (FAILED(created) || renderTarget_ == nullptr) {
        renderTarget_ = nullptr;
        return false;
    }
    backBufferWidth_ = static_cast<unsigned>(width);
    backBufferHeight_ = static_cast<unsigned>(height);
    return true;
}

void UIManager::releaseRenderer() {
    // Reverse of creation, and only ever after the atlas cache has handed its
    // views back. The brand mark is released here too, before the device.
    brandLogo_.release();
    proxyFlags_.release();
    atlas_.clear();
    context_.atlas = nullptr;
    if (renderTarget_ != nullptr) {
        renderTarget_->Release();
        renderTarget_ = nullptr;
    }
    if (swapChain_ != nullptr) {
        swapChain_->Release();
        swapChain_ = nullptr;
    }
    if (d3dContext_ != nullptr) {
        d3dContext_->Release();
        d3dContext_ = nullptr;
    }
    if (d3dDevice_ != nullptr) {
        d3dDevice_->Release();
        d3dDevice_ = nullptr;
    }
    backBufferWidth_ = 0;
    backBufferHeight_ = 0;
}

void UIManager::presentFrame(float red, float green, float blue) {
    ImGui::Render();
    // Skip only the main swap chain when minimized; the Console has its own.
    if (d3dContext_ != nullptr && glfwGetWindowAttrib(window_, GLFW_ICONIFIED) != GLFW_TRUE &&
        resizeBackBuffer()) {
        const float clear[4] = {red, green, blue, 1.0f};
        d3dContext_->OMSetRenderTargets(1, &renderTarget_, nullptr);
        d3dContext_->ClearRenderTargetView(renderTarget_, clear);
        ImGui_ImplDX11_RenderDrawData(ImGui::GetDrawData());
        // The software frame cap also applies when Present returns immediately on RDP.
        static_cast<void>(swapChain_->Present(1, 0));
    }
    ImGui::UpdatePlatformWindows();
    ImGui::RenderPlatformWindowsDefault();
}

void UIManager::shutdown() {
    // The cache owns shader resource views, so it has to give them back before the
    // renderer backend and the device go down. The same ordering rule the OpenGL
    // build had, for the same reason.
    atlas_.clear();
    context_.atlas = nullptr;
    if (imguiContext_ == nullptr) {
        releaseRenderer();
        return;
    }
    ImGui_ImplDX11_Shutdown();
    ImGui_ImplGlfw_Shutdown();
    ImGui::DestroyContext();
    imguiContext_ = nullptr;
    if (window_ != nullptr) {
        // After the back end, before the window: the swap chain holds the window.
        releaseRenderer();
        glfwDestroyWindow(window_);
        window_ = nullptr;
    }
    glfwTerminate();
    LUM_INFO(kSubsystem, "UI shut down");
}

const char* UIManager::windowTitle() const {
    if (title_.empty()) {
        return ZEPHYR_DISPLAY_NAME;
    }
    return title_.c_str();
}

void UIManager::focusPage(Page page) {
    if (page < Page::Count) {
        page_ = page;
    }
}

UIManager::SettingsStatus UIManager::settingsStatus() const {
    SettingsStatus status;
    // The version row always reads from the compiled constants, so it is right
    // before any config has been read and cannot drift from the binary.
    status.version = std::string("v") + ZEPHYR_VERSION_STRING + " · " + ZEPHYR_CHANNEL;

    // Update indicator. An empty manifest is a legitimate configuration, not a
    // failure, so it says "off" rather than showing an error the user cannot
    // clear without editing a file.
    if (context_.app != nullptr) {
        const core::UpdateChecker& updates = context_.app->updates;
        switch (updates.state()) {
        case core::UpdateState::Checking:
            status.updateText = "Checking...";
            status.updateKind = StatusKind::Neutral;
            break;
        case core::UpdateState::UpToDate:
            status.updateText = "Up to date";
            status.updateClickable = true;
            status.updateKind = StatusKind::Success;
            break;
        case core::UpdateState::Available: {
            const std::optional<core::ReleaseInfo> release = updates.release();
            status.updateClickable = true;
            status.updateText = release.has_value() && !release->version.empty()
                                    ? "Update " + release->version
                                    : "Update available";
            status.updateKind = StatusKind::Warning;
            break;
        }
        case core::UpdateState::Failed:
            status.updateText = "Update check failed";
            status.updateKind = StatusKind::Error;
            status.updateClickable = true;
            break;
        case core::UpdateState::Disabled:
            status.updateText = "Disabled";
            status.updateKind = StatusKind::Neutral;
            break;
        case core::UpdateState::Idle:
        default:
            status.updateText = "Ready";
            status.updateKind = StatusKind::Neutral;
            status.updateClickable = true;
            break;
        }
    }

    // License summary (PRD L-2, L-3). The card shows identity and bot cap first,
    // then a separate absolute expiry date alongside the remaining-day status.
    if (licenseService_ != nullptr) {
        const net::LicenseState active = licenseService_->describeActive();
        if (active.active) {
            std::string line = active.licensee.empty() ? active.edition : active.licensee;
            if (line.empty()) {
                line = "licensed";
            }
            status.licenseExpiry = licenseExpiryText(active.expiresAt);
            status.licenseText = line;
            if (active.maxBots > 0) {
                line += " · " + std::to_string(active.maxBots) +
                        (active.maxBots == 1 ? " bot" : " bots");
            }
            if (active.expiresAt > 0) {
                if (active.daysRemaining < 0) {
                    line += " · expired";
                    status.licenseKind = StatusKind::Error;
                } else {
                    line += " · " + std::to_string(active.daysRemaining) +
                            (active.daysRemaining == 1 ? " day left" : " days left");
                    // A week or less is where a user needs to act, so the line
                    // turns amber before it turns red.
                    status.licenseKind = active.daysRemaining <= 7 ? StatusKind::Warning
                                                                    : StatusKind::Success;
                }
            } else {
                status.licenseKind = StatusKind::Success;
            }
            // The offline case still wins the colour: a license that cannot be
            // confirmed is a different warning from one that is running out.
            if (active.offlineGrace) {
                status.licenseKind = StatusKind::Warning;
            }
            status.licenseText = line;
        }
    }
    return status;
}

void UIManager::openExternalUrl(const char* url) const {
    if (url == nullptr || *url == '\0') {
        return;
    }
    // The app runs elevated (PRD v0.2 ADM-1/ADM-2), and a plain ShellExecute
    // hands the URL to a browser that then inherits this process's elevated
    // token (UIPI): the browser runs as administrator for the whole session,
    // with the elevated user's profile and its own attack surface. ADM-7 asks
    // for `explorer.exe <url>` instead -- explorer is the shell broker, already
    // running unelevated, and it opens the link in a normal-privilege browser.
    // Explorer is the only launcher used here: it is at a fixed path under the
    // Windows directory, so no PATH lookup can redirect it, and it is already
    // running at medium integrity so the child is not elevated.
    char explorerPath[MAX_PATH] = {};
    const UINT len = GetWindowsDirectoryA(explorerPath, MAX_PATH);
    if (len == 0 || len >= MAX_PATH) {
        notify("Could not open the browser.", StatusKind::Error);
        return;
    }
    std::string launcher(explorerPath);
    launcher.append("\\explorer.exe");
    const intptr_t result = reinterpret_cast<intptr_t>(
        ShellExecuteA(nullptr, "open", launcher.c_str(), url, nullptr, SW_SHOWNORMAL));
    if (result <= 32) {
        notify("Could not open the browser.", StatusKind::Error);
    }
}

void UIManager::requestUpdateCheck() {
    if (context_.app == nullptr) {
        return;
    }
    core::UpdateChecker& updates = context_.app->updates;
    if (updates.manifestUrl().empty()) {
        notify("Update checks are off: no manifest URL is configured.", StatusKind::Neutral);
        return;
    }
    // checkNow enforces the minimum interval itself, so a double click is not a
    // request storm. "Already running" and "disabled" are not failures and say
    // nothing; only a real failure is worth a toast.
    const Status checked = updates.checkNow();
    if (!checked && checked.error().code() == ErrorCode::UPDATE_CHECK_FAILED) {
        notify(checked.error().toString(), StatusKind::Error);
    }
}

void UIManager::drawRecommendedUpdate() {
    if (context_.app == nullptr) return;
    const auto settings = context_.app->license.clientSettings();
    const std::string& latest = settings.latestVersion;
    if (latest != promptedRelease_ && !latest.empty() &&
        core::compareVersions(latest, ZEPHYR_VERSION_STRING) > 0) {
        promptedRelease_ = latest;
        ImGui::OpenPopup("Update recommended");
    }
    if (ImGui::BeginPopupModal("Update recommended", nullptr,
                               ImGuiWindowFlags_AlwaysAutoResize | ImGuiWindowFlags_NoMove)) {
        ImGui::Text("Installed: v%s", ZEPHYR_VERSION_STRING);
        ImGui::Text("Recommended: v%s", promptedRelease_.c_str());
        ImGui::TextUnformatted("Get the latest release via /license on Discord.");
        if (ImGui::Button("Join Discord")) {
            openExternalUrl(settings.discordUrl.starts_with("https://")
                                ? settings.discordUrl.c_str() : core::discord::kInviteUrl);
            ImGui::CloseCurrentPopup();
        }
        ImGui::SameLine();
        if (ImGui::Button("Later")) ImGui::CloseCurrentPopup();
        ImGui::EndPopup();
    }
}

bool UIManager::foreground() const {
    for (const ImGuiViewport* viewport : ImGui::GetPlatformIO().Viewports) {
        auto* window = static_cast<GLFWwindow*>(viewport->PlatformHandle);
        if (window && glfwGetWindowAttrib(window, GLFW_FOCUSED) == GLFW_TRUE &&
            glfwGetWindowAttrib(window, GLFW_ICONIFIED) != GLFW_TRUE) return true;
    }
    return false;
}

int UIManager::frameLimit() const {
    if (frameLimitEdit_) return *frameLimitEdit_;
    return context_.app == nullptr ? kDefaultFrameLimit
        : clampFrameLimit(context_.app->config.getInt(kFrameLimitKey, kDefaultFrameLimit));
}

bool UIManager::processInput() {
    if (window_ == nullptr) {
        return false;
    }
    glfwPollEvents();
    using Clock = std::chrono::steady_clock;
    const auto started = Clock::now();
    const int limit = frameLimit();
    // Wake for the next main-thread service tick or draw deadline, whichever
    // comes first. An input event can change focus while we're waiting.
    while (lastFrameTime_ != Clock::time_point{} && !glfwWindowShouldClose(window_)) {
        const bool active = foreground();
        const auto now = Clock::now();
        const auto pump = active ? kForegroundPumpInterval : kBackgroundPumpInterval;
        const auto timeToPump = std::chrono::duration<double>(started + pump - now);
        const auto timeToDraw =
            frameInterval(limit, active) - std::chrono::duration<double>(now - lastFrameTime_);
        const auto remaining = std::min(timeToPump, timeToDraw);
        if (remaining.count() <= 0.0) break;
        glfwWaitEventsTimeout(remaining.count());
    }
    if (glfwWindowShouldClose(window_)) {
        windowShouldClose_ = true;
        return false;
    }
    return true;
}

bool UIManager::renderFrame() {
    if (window_ == nullptr || imguiContext_ == nullptr) {
        return false;
    }
    if (!processInput()) {
        return false;
    }

    const auto now = std::chrono::steady_clock::now();
    const bool firstFrame = lastFrameTime_ == std::chrono::steady_clock::time_point{};
    const auto interval = frameInterval(frameLimit(), foreground());
    const auto elapsed = firstFrame ? interval : std::chrono::duration<double>(now - lastFrameTime_);
    if (elapsed < interval) return true;
    lastFrameTime_ = now;
    if (glfwGetWindowAttrib(window_, GLFW_ICONIFIED) != GLFW_TRUE) updateDpi();

    // One clock for every tween in the interface, advanced before anything
    // draws so a widget cannot see a different delta from its neighbour.
    anim::beginFrame(static_cast<float>(elapsed.count()));
    anim::setEnabled(animationEnabled());
    context_.performanceMode = context_.app != nullptr &&
        context_.app->config.getBool("appearance.performance_mode", false);
    context_.hideJammerBotNames = context_.app != nullptr &&
        context_.app->config.getBool("appearance.hide_jammer_bot_names", false);
    if (context_.app != nullptr &&
        activeTheme().compactRows != context_.app->config.getBool("appearance.compact_rows", false)) {
        refreshTheme();
    }
    applyPendingTheme();

    ImGui_ImplDX11_NewFrame();
    ImGui_ImplGlfw_NewFrame();
    ImGui::NewFrame();

    if (ImGui::IsKeyPressed(ImGuiKey_Escape, false)) closeCommandPalette();
    if (ImGui::GetIO().KeyCtrl && ImGui::IsKeyPressed(ImGuiKey_Slash, false)) {
        if (showCommandPalette_) {
            closeCommandPalette();
        } else {
            showCommandPalette_ = true;
            commandPaletteQuery_.clear();
        }
    }

    // A finished sign in has to be taken before anything draws, so the gate and
    // the host agree on which one is showing for this frame.
    loginController_.poll();
    // The license manager is the source of truth, not the gate's own flag. A
    // redeem or a sign out done from the footer popup never goes through the
    // login controller, so reading only loginState_.signedIn would leave the
    // gate on screen after a successful redeem, or let a signed out app keep
    // running. The refusal clamp below still runs after this, which is what
    // makes a revoked license win over both.
    signedIn_ = loginState_.signedIn ||
                (context_.app != nullptr && context_.app->license.isActive());
    if (loginController_.takeJustSignedIn()) {
        const int bots = loginState_.maxBots;
        notify(bots > 0 ? "License accepted: " + std::to_string(bots) +
                              (bots == 1 ? " bot." : " bots.")
                        : "License accepted.",
               StatusKind::Success);
        if (loginState_.firstActivation) {
            notify("This license is now bound to this PC.", StatusKind::Neutral);
        }
    }
    // A license the server refused takes the gate back, and the gate shows the
    // server's own reason. Without this the app would keep running bots on a
    // license that was revoked ten seconds ago, which is the one thing the
    // heartbeat exists to prevent.
    if (licenseRefusedByServer()) {
        signedIn_ = false;
        const std::string refusal = licenseRefusalText();
        const size_t colon = refusal.find(core::AppContext::kRefusalSeparator);
        const std::string reason =
            colon == std::string::npos ? "revoked" : refusal.substr(0, colon);
        const std::string message =
            colon == std::string::npos
                ? refusal
                : refusal.substr(colon + core::AppContext::kRefusalSeparator.size());
        loginController_.applyRefusal(reason, message);
    }
    // Grows the window out of the gate once, on the frame the state flips. The
    // gate is a small dialog and the working layout is not, so this is where the
    // app stops looking like a login box.
    // DEV: a Debug build can skip the license gate with ZEPHYR_DEV_BYPASS_GATE
    // so the working layout can be inspected without a live license. Release is
    // unaffected -- the flag is compiled out and the gate always runs there.
#ifndef NDEBUG
    static const bool kDevBypassGate = std::getenv("ZEPHYR_DEV_BYPASS_GATE") != nullptr;
#else
    static const bool kDevBypassGate = false;
#endif
    // A tampered process is unlicensed by policy, the same as a missing license:
    // a run that failed the integrity check is gated even if the license cache
    // is intact. This is the second place the same fact is enforced, so a patch
    // that only flips the UI's signedIn_ does not open the app.
    const bool gated = (core::SecurityIntegrity::tampered() || !signedIn_) && !kDevBypassGate;

    setGatedLayout(gated);
    if (gated) {
        if (console_ != nullptr) console_->closeFloating();
        loginView_.setScale(dpiScale_);
        drawLicenseGate();
        const Palette gateColors = ::zephyr::ui::palette();
        presentFrame(gateColors.background.x, gateColors.background.y,
                     gateColors.background.z);
        // After present, never inside the ImGui frame: a resize delivered
        // mid-frame would move io.DisplaySize under the layout that was just
        // built. The next frame starts at the new size.
        fitGateToCard();
        // A drop on the gate has no importer; do not keep it for a page that
        // happened to be open behind the gate.
        droppedFiles_.clear();
        return !windowShouldClose_;
    }

    beginHost();
    drawTitleBar();
    // Global navigation chooses the workspace; page-local tabs start directly
    // underneath it, without a second page-title strip.
    page_ = drawTopNavigation(page_, lastTool_);
    ImGui::Separator();
    // A .txt dropped on the window belongs to the page that knows how to read
    // it. Anywhere else it is a mistake worth naming rather than a file that
    // silently goes nowhere.
    if (!droppedFiles_.empty()) {
        if (page_ == Page::Proxy) {
            context_.droppedFiles = std::move(droppedFiles_);
            droppedFiles_.clear();
        } else {
            notify("Drop .txt files on the Proxy page", StatusKind::Warning);
            droppedFiles_.clear();
        }
    }
    if (beginContentRegion(page_ == Page::Bots)) {
        drawPage(page_);
        context_.droppedFiles.clear();
        // A panel asked for the World page this frame; the switch happens after
        // it has drawn so the click that caused it is not swallowed.
        if (context_.requestWorldPage) {
            context_.requestWorldPage = false;
            page_ = Page::World;
        }
        // A panel asked for a different page this frame; like the World request
        // above, the switch happens after it has drawn so the click that caused
        // it is not swallowed by the page it was drawn on.
        if (context_.requestPage >= 0) {
            page_ = pageFromIndex(context_.requestPage);
            context_.requestPage = -1;
        }
        if (context_.openConsoleForBot != 0) {
            // PRD C-4. The filter is applied before the page switch so the
            // Console's first drawn frame is already the right one — switching
            // first would show every bot's lines for a frame.
            const uint32_t botId = context_.openConsoleForBot;
            const std::string botName = context_.consoleBotName;
            context_.openConsoleForBot = 0;
            context_.consoleBotName.clear();
            if (console_ != nullptr) {
                console_->focusBot(botId, botName);
            }
            if (console_ != nullptr && console_->floating()) console_->focusFloating();
            else page_ = Page::Console;
        }
        if (context_.openBotLogsFor != 0) {
            // The Bots table's Log action: the bot's own Logs tab, not the
            // fleet-wide Console. Selection and section are set here because a
            // panel may not move the page it does not own; the sub-tab is handed
            // to the detail panel so its next frame opens where the row said.
            const uint32_t botId = context_.openBotLogsFor;
            const int logTab = context_.openBotLogsTab;
            context_.openBotLogsFor = 0;
            context_.openBotLogsTab = 1;
            context_.selectedBotId = botId;
            context_.botsSection = 0;
            page_ = Page::Bots;
            if (botDetail_ != nullptr) {
                botDetail_->focusLogs(logTab);
            }
        }
        if (context_.requestAssetReload) {
            // The panel only edits the setting. Re-probing the install and
            // repointing the GL cache both belong here, because the cache is
            // owned by this class and has to be emptied while the context is
            // still current.
            context_.requestAssetReload = false;
            context_.app->refreshGameAssets();
            atlas_.clear();
            syncAssetRoot();
        }
    }
    endContentRegion();
    drawRecommendedUpdate();
    endHost();
    if (console_ != nullptr && console_->drawFloating(context_)) {
        page_ = Page::Console;
        if (glfwGetWindowAttrib(window_, GLFW_ICONIFIED) == GLFW_TRUE) glfwRestoreWindow(window_);
        glfwFocusWindow(window_);
    }
    if (scripts_ != nullptr && scripts_->drawFloating(context_)) {
        page_ = Page::Executor;
        if (glfwGetWindowAttrib(window_, GLFW_ICONIFIED) == GLFW_TRUE) glfwRestoreWindow(window_);
        glfwFocusWindow(window_);
    }

    drawCommandPalette();
    drawNotifications();
    // The license popup is drawn last so it sits above the palette and the
    // toasts; it is a dialog, and a dialog should never be behind one.
    if (licenseDialog_ != nullptr && licenseService_ != nullptr) {
        licenseDialog_->draw(licenseService_, context_.app->tasks);
    }

    const ThemePalette& colors = zephyr::ui::activeTheme().palette;
    presentFrame(colors.background.x, colors.background.y, colors.background.z);
    return !windowShouldClose_;
}

bool UIManager::licenseRefusedByServer() const {
    if (context_.app == nullptr) {
        return false;
    }
    return context_.app->licenseRefused();
}

std::string UIManager::licenseRefusalText() const {
    if (context_.app == nullptr) {
        return {};
    }
    return context_.app->licenseRefusalReason();
}

void UIManager::drawLicenseGate() {
    const ImGuiViewport* viewport = ImGui::GetMainViewport();
    const ThemePalette& colors = zephyr::ui::activeTheme().palette;

    // The gate owns the whole viewport: there is nothing to dock it into, and
    // the app behind it does not exist yet.
    ImGui::SetNextWindowViewport(viewport->ID);
    ImGui::SetNextWindowPos(viewport->WorkPos);
    ImGui::SetNextWindowSize(viewport->WorkSize);
    ImGui::PushStyleColor(ImGuiCol_WindowBg, ImVec4(colors.background.x, colors.background.y,
                                                    colors.background.z, colors.background.w));
    // Zero window padding so the title bar reaches the top-right corner and the
    // card centres against the full window width, not an inset region.
    ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(0.0f, 0.0f));
    ImGui::Begin("##license_gate", nullptr,
                 ImGuiWindowFlags_NoDecoration | ImGuiWindowFlags_NoMove |
                     ImGuiWindowFlags_NoScrollbar | ImGuiWindowFlags_NoScrollWithMouse |
                     ImGuiWindowFlags_NoSavedSettings);

    // The gate carries the same custom title bar as the working layout, so the
    // window can still be moved and minimised while no license is in place. The
    // maximise button is absent: the dialog is fixed.
    drawTitleBar();

    // The window and its chrome stay here; the card is entirely the view's
    // business. Geometry, content, the error banner and the footer all come from
    // the design tokens over the LoginState.
    loginView_.render(loginState_, loginController_);

    ImGui::End();
    ImGui::PopStyleVar();
    ImGui::PopStyleColor();
}

void UIManager::drawPage(Page page) {
    // The page's own name and purpose, above everything the page draws. It is
    // the same line on every page, so it is drawn here rather than in each
    // panel: a panel that forgot it would be the one page without a title.
    if (isToolsPage(page)) {
        constexpr Page tools[] = {Page::World, Page::Console};
        const char* labels[] = {pageDescriptor(tools[0]).label, pageDescriptor(tools[1]).label};
        const int current = page == Page::World ? 0 : 1;
        const int pressed = sectionTabs("tools_sections", current, labels, IM_ARRAYSIZE(tools));
        if (pressed >= 0) page = tools[pressed];
        page_ = lastTool_ = page;
    }
    if (page != Page::Bots && !isToolsPage(page)) pageHeader(page);
    switch (page) {
    case Page::Bots: {
        const char* sections[] = {"Fleet", "Players"};
        const int pressed = sectionTabs("bots_sections", context_.botsSection, sections, 2);
        if (pressed >= 0) {
            context_.botsSection = pressed;
        }
        if (context_.botsSection == 0) {
            if (bots_ != nullptr) {
                bots_->draw(context_, botDetail_.get());
            }
        } else if (players_ != nullptr) {
            // Players moved here when List became the fleet table: this is the
            // page a user opens when they care about who is in a world, and it
            // keeps them one click from the bot that is in it.
            players_->draw(context_);
        }
        break;
    }
    case Page::List: {
        // The List page is the fleet table. Players used to live here; they now
        // sit on a sub-tab of the Bots page, because that is the page a user
        // opens when they care about who is in a world.
        if (fleet_ != nullptr) {
            fleet_->draw(context_);
        }
        break;
    }
    case Page::World:
        if (world_ != nullptr) {
            world_->draw(context_);
        }
        break;
    case Page::Executor:
        // Scripts only. Console used to share this page as a second tab, which
        // gave the log half the width and hid it behind a switch; it is a page of
        // its own now (PRD v0.1 §5).
        if (scripts_ != nullptr) {
            scripts_->draw(context_);
        }
        break;
    case Page::Console:
        if (console_ != nullptr) {
            console_->draw(context_);
        }
        break;
    case Page::Proxy:
        if (proxy_ != nullptr) {
            proxy_->draw(context_, proxyFlags_.texture());
        }
        break;
    case Page::Database:
        if (items_ != nullptr) {
            items_->draw(context_);
        }
        break;
    case Page::Settings:
        drawSettings();
        break;
    case Page::Count:
        break;
    }
}

void UIManager::drawSettings() {
    core::AppContext& app = *context_.app;
    const SettingsStatus status = settingsStatus();
    auto& telemetry = bot::TelemetryCollector::instance();
    telemetry.requestStatus(app.tasks);
    const auto live = telemetry.status();

    const auto toggle = [&](const char* key, const char* label, bool fallback, float width = 0.0f) {
        bool value = app.config.getBool(key, fallback);
        if (toggleSwitch(key, label, value, width)) {
            app.config.setBool(key, value);
            const Status saved = app.config.save(app.configPath());
            if (!saved) {
                app.config.setBool(key, !value);
                notify(saved.error().toString(), StatusKind::Error);
            }
        }
    };
    const auto drawSocialLink = [&](const char* label, const char* url) {
        ImGui::PushID(label);
        const bool pressed = ImGui::SmallButton(label);
        setTooltip(url);
        ImGui::PopID();
        if (pressed) openExternalUrl(url);
    };
    // The theme selector. Six fixed presets: the user picks one, and cannot
    // edit a colour, create a theme or import one (REWORKUI.md 4.4). Each
    // option carries a colour preview, the theme's name and a checkmark when
    // it is the selected one -- the checkmark rather than the colour alone,
    // because a colour is not a state a colour-blind user can read.
    const auto themeSelector = [&] {
        ThemePreset chosen = activeTheme().preset;
        if (themePresetSelector("settings_theme", chosen)) {
            setThemePreset(chosen);
        }
    };

    const auto performance = [&] {
        ImGui::PushID("settings_performance");
        formSection("Performance");
        {
            int limit = frameLimit();
            ImGui::TextUnformatted("FPS limit");
            ImGui::SetNextItemWidth(-1.0f);
            if (ImGui::SliderInt("##frame_limit", &limit, kMinFrameLimit, kMaxFrameLimit,
                                "%d FPS", ImGuiSliderFlags_AlwaysClamp)) {
                frameLimitEdit_ = limit;
            }
            if (ImGui::IsItemDeactivatedAfterEdit() && frameLimitEdit_) {
                const auto previous = app.config.getInt(kFrameLimitKey, kDefaultFrameLimit);
                app.config.setInt(kFrameLimitKey, *frameLimitEdit_);
                frameLimitEdit_.reset();
                const Status saved = app.config.save(app.configPath());
                if (!saved) {
                    app.config.setInt(kFrameLimitKey, previous);
                    notify(saved.error().toString(), StatusKind::Error);
                }
            }
            propertyRow("Current frame rate",
                        std::to_string(std::lround(ImGui::GetIO().Framerate)) + " FPS");
            toggle("appearance.performance_mode", "Simplified world rendering", false);
        }
        ImGui::PopID();
    };

    const auto appearance = [&] {
        ImGui::PushID("settings_appearance");
        formSection("Appearance");
        {
            themeSelector();
            ImGui::Spacing();
            toggle("appearance.compact_rows", "Compact rows", true);
            toggle("appearance.animate", "Animations", true);
            toggle("appearance.hide_jammer_bot_names", "Hide bot names in jammed worlds", false);
        }
        ImGui::PopID();
    };
    const auto preferences = [&] {
        ImGui::PushID("settings_startup");
        formSection("Startup");
        {
            toggle("bots.auto_start", "Start bots on launch", false);
        }
        ImGui::PopID();

        ImGui::Spacing();
        ImGui::PushID("settings_bot_network");
        formSection("Bot connection");
        {
            toggle("bots.ignore_hosts_for_direct", "Direct without hosts", false);
            ImGui::SetItemTooltip("Ignores hosts-file overrides only for direct connections. Proxy pool and custom SOCKS5 take precedence on the next Start/Reconnect.");
        }
        ImGui::PopID();

    };
    const auto account = [&] {
        ImGui::PushID("settings_license");
        formSection("License");
        {
            if (status.licenseText.empty()) {
                mutedText("No active license");
            } else {
                textEllipsized(status.licenseText, ImGui::GetContentRegionAvail().x,
                               status.licenseKind);
                propertyRow("Expires at", status.licenseExpiry, status.licenseKind);
                if (actionButton(icon::User, "Manage license", licenseDialog_ != nullptr)) {
                    licenseDialog_->open();
                }
                if (actionButton(icon::SignOut, "Sign out", licenseService_ != nullptr)) {
                    licenseService_->signOut();
                    loginState_.signedIn = false;
                    loginState_.phase = login::LoginPhase::Idle;
                    loginState_.error.reset();
                    page_ = Page::Bots;
                }
            }
        }
        ImGui::PopID();

        ImGui::Spacing();
        formSection("Zephyr activity");
        if (live.ok && live.updatedAt > 0 && live.onlineClients >= 0) {
            propertyRow("Online clients", formatCount(static_cast<uint64_t>(live.onlineClients)));
        }
        if (live.ok && live.reportingBots >= 0) {
            propertyRow("Reporting bots", formatCount(static_cast<uint64_t>(live.reportingBots)));
        }
        if (app.bots != nullptr) propertyRow("Bots online here", formatCount(app.bots->stats().online));

        const bool monitoring = app.config.getBool("monitor.enabled", false);
        const bool hasState = monitoring && live.ok && !live.state.empty() &&
                              live.state != "INSUFFICIENT_DATA" &&
                              live.state != "MONITORING_UNAVAILABLE";
        const bool hasCount = live.ok && live.playersOnline > 0;
        const bool hasOfficial = live.ok && live.officialFresh &&
            ((live.officialStatus == "up" && live.officialPlayers > 0) ||
             live.officialStatus == "maintenance");
        const bool hasDrop = live.ok && live.dropAvailable;
        if (hasState || hasCount || hasOfficial || hasDrop || live.lastBanAt > 0) {
            ImGui::Spacing();
            formSection("Banwave status");
            if (hasState) {
                const auto stateKind = live.state == "SUSPECTED_BANWAVE" || live.state == "SERVER_UNAVAILABLE"
                    ? StatusKind::Error : live.state == "NORMAL" ? StatusKind::Success : StatusKind::Warning;
                std::string state = live.state;
                std::replace(state.begin(), state.end(), '_', ' ');
                propertyRow("Status", state, stateKind);
            }
            if (hasCount) {
                propertyRow("Players online", formatCount(static_cast<uint64_t>(live.playersOnline)));
            }
            if (hasOfficial) {
                propertyRow("Official site", live.officialStatus == "maintenance"
                    ? "Maintenance" : formatCount(static_cast<uint64_t>(live.officialPlayers)));
            }
            char percent[32];
            if (hasDrop) {
                std::snprintf(percent, sizeof(percent), "%.2f%%", live.playerDropPercent);
                propertyRow("Player drop", percent);
            }
            if (live.lastBanAt > 0) {
                std::snprintf(percent, sizeof(percent), "%.2f%%", live.lastBanRate);
                propertyRow("Last suspected drop", percent);
            }
        }

        ImGui::Spacing();
        ImGui::PushID("settings_updates");
        formSection("Updates");
        {
            propertyRow("Version", status.version);
            propertyRow("Status", status.updateText, status.updateKind);
            if (actionButton(icon::Refresh, "Check for updates", status.updateClickable)) {
                requestUpdateCheck();
            }
        }
        ImGui::PopID();
        ImGui::Spacing();
        ImGui::PushID("settings_links");
        formSection("Links");
        {
            const auto links = app.license.clientSettings();
            drawSocialLink("Discord", links.discordUrl.starts_with("https://")
                                            ? links.discordUrl.c_str() : core::discord::kInviteUrl);
            ImGui::SameLine();
            drawSocialLink("TikTok", "https://www.tiktok.com/@zephyrgrowtopia");
            ImGui::SameLine();
            drawSocialLink("Hub", links.hubUrl.starts_with("https://")
                                       ? links.hubUrl.c_str() : core::kHubUrl);
        }
        ImGui::PopID();
    };

    const auto banwave = [&] {
        ImGui::PushID("settings_banwave");
        formSection("Banwave Monitor");
        {
            toggle("monitor.enabled", "Enable Banwave Monitor", false);
            toggle("monitor.auto_disconnect", "Auto Disconnect", false);
            toggle("monitor.auto_reconnect", "Auto Reconnect", false);

            bool committed = false;
            const auto threshold = [&](const char* key, const char* label, double fallback) {
                float value = static_cast<float>(app.config.getDouble(key, fallback));
                ImGui::TextUnformatted(label);
                ImGui::SetNextItemWidth(-1.0f);
                ImGui::PushID(key);
                if (ImGui::SliderFloat("##v", &value, 0.0f, 100.0f, "%.2f%%",
                                       ImGuiSliderFlags_AlwaysClamp)) {
                    // Snap to the PRD's 0.01 step so the file and the display
                    // can never disagree about the value.
                    app.config.setDouble(key, std::round(value * 100.0) / 100.0);
                }
                ImGui::PopID();
                committed = committed || ImGui::IsItemDeactivatedAfterEdit();
            };
            threshold("monitor.min_threshold", "Min threshold", 0.00);
            threshold("monitor.max_threshold", "Max threshold", 0.60);

            // Keep min < max inside 0.00-100.00. A user who drags one end past
            // the other would silently disarm the disconnect trigger, so the
            // *other* end moves instead. One save, no phantom edit.
            const double storedMin = app.config.getDouble("monitor.min_threshold", 0.0);
            const double storedMax = app.config.getDouble("monitor.max_threshold", 0.60);
            double minV = std::clamp(storedMin, 0.0, 100.0);
            double maxV = std::clamp(storedMax, 0.0, 100.0);
            if (minV >= maxV) {
                minV = std::round(minV * 100.0) / 100.0;
                if (minV >= 100.0) {
                    minV = 99.99;
                }
                maxV = std::round((minV + 0.01) * 100.0) / 100.0;
            }
            if (minV != storedMin || maxV != storedMax) {
                app.config.setDouble("monitor.min_threshold", minV);
                app.config.setDouble("monitor.max_threshold", maxV);
                committed = true;
            }
            if (committed) {
                const Status saved = app.config.save(app.configPath());
                if (!saved) {
                    notify(saved.error().toString(), StatusKind::Error);
                }
            }

            const size_t held = bot::BanwaveConnectionManager::instance().armedCount();
            if (held > 0) {
                ImGui::Spacing();
                if (actionButton(icon::Refresh, "Resume held bots", true)) {
                    if (app.bots != nullptr) {
                        bot::BanwaveConnectionManager::instance().resumeAll(*app.bots);
                    }
                }
                mutedText(std::to_string(held) + " bot(s) held offline by the monitor");
            }
        }
        ImGui::PopID();
    };

    if (beginPanelPage("settings", ImVec2(), ImGuiWindowFlags_NoScrollbar | ImGuiWindowFlags_NoScrollWithMouse)) {
        const float width = ImGui::GetContentRegionAvail().x;
        const float gap = ImGui::GetStyle().ItemSpacing.x;
        const bool split = width >= space(133);
        const float accountWidth = split ? std::clamp(width * 0.38f, space(66), space(92)) : 0.0f;
        if (ImGui::BeginChild("##settings_controls",
                              ImVec2(split ? width - accountWidth - gap : 0.0f, 0.0f),
                              ImGuiChildFlags_Borders)) {
            preferences();
            ImGui::Spacing();
            appearance();
            ImGui::Spacing();
            performance();
            ImGui::Spacing();
            banwave();
            if (!split) {
                ImGui::Spacing();
                account();
            }
        }
        ImGui::EndChild();
        if (split) {
            ImGui::SameLine();
            if (ImGui::BeginChild("##settings_account", ImVec2(accountWidth, 0.0f),
                                  ImGuiChildFlags_Borders)) account();
            ImGui::EndChild();
        }
    }
    endPanelPage();
}

void UIManager::closeCommandPalette() {
    // Not hidden outright: the flag drops and the open amount eases back down,
    // so the palette leaves the same way it arrived.
    showCommandPalette_ = false;
}

void UIManager::drawCommandPalette() {
    if (imguiContext_ == nullptr) {
        return;
    }
    // The palette is the only overlay in the application, so it is also the only
    // place worth spending motion on: it slides down a few pixels and fades in,
    // and the reverse on the way out. It keeps drawing for the length of the
    // fade, which is why the closing check is on the eased value and not on the
    // flag.
    const float target = showCommandPalette_ ? 1.0f : 0.0f;
    paletteOpen_ = anim::approach(paletteOpen_, target, 16.0f);
    if (paletteOpen_ < 0.01f && !showCommandPalette_) {
        return;
    }
    const float eased = anim::ease(paletteOpen_);
    const bool opening = showCommandPalette_;

    const ImGuiViewport* viewport = ImGui::GetMainViewport();
    const float width = std::clamp(viewport->Size.x * 0.42f, 280.0f, 520.0f);
    const ImVec2 pos(viewport->Pos.x + (viewport->Size.x - width) * 0.5f,
                     viewport->Pos.y + viewport->Size.y * 0.16f - 6.0f * (1.0f - eased));
    ImGui::SetNextWindowPos(pos);
    ImGui::SetNextWindowSize(ImVec2(width, 0.0f));
    if (opening) {
        ImGui::SetNextWindowFocus();
    }
    ImGui::PushStyleVar(ImGuiStyleVar_Alpha, eased);
    // NoInputs while leaving, so a palette on its way out cannot swallow a
    // click meant for the page underneath.
    ImGuiWindowFlags flags = ImGuiWindowFlags_NoResize | ImGuiWindowFlags_NoMove |
                             ImGuiWindowFlags_NoCollapse | ImGuiWindowFlags_NoSavedSettings |
                             ImGuiWindowFlags_NoScrollWithMouse;
    if (!opening) {
        flags |= ImGuiWindowFlags_NoInputs;
    }
    const bool visible = ImGui::Begin("##command_palette", nullptr, flags);
    if (visible) {
        const ThemePalette& p = zephyr::ui::activeTheme().palette;
        ImGui::PushStyleColor(ImGuiCol_Text, ImVec4(p.textDim.x, p.textDim.y, p.textDim.z, 1.0f));
        ImGui::TextUnformatted(icon::label(icon::Console, "Command"));
        ImGui::PopStyleColor();
        ImGui::SameLine();
        mutedText("Type to filter, Enter to run, Esc to close");

        char buffer[256] = "";
        std::strncpy(buffer, commandPaletteQuery_.c_str(), sizeof(buffer) - 1);
        ImGui::SetNextItemWidth(-1.0f);
        const bool submitted = ImGui::InputText("##command", buffer, sizeof(buffer),
                                                ImGuiInputTextFlags_EnterReturnsTrue);
        // Assigned every frame, not only on Enter: the match loop below reads
        // this, so assigning it on submit alone meant typing narrowed nothing
        // and the hint ("type to filter") was false. Same pattern as searchInput.
        commandPaletteQuery_ = buffer;
        if (submitted) {
            if (context_.commands != nullptr) {
                context_.runCommand(commandPaletteQuery_);
            }
            closeCommandPalette();
        }
        if (opening) {
            ImGui::SetKeyboardFocusHere(-1);
        }

        ImGui::Separator();
        if (context_.commands != nullptr) {
            const std::vector<std::string> matches = context_.commands->search(commandPaletteQuery_);
            for (const std::string& name : matches) {
                if (ImGui::Selectable(name.c_str(), false)) {
                    commandPaletteQuery_ = name;
                    context_.runCommand(name);
                    closeCommandPalette();
                }
            }
            if (matches.empty()) {
                mutedText(commandPaletteQuery_.empty() ? "type a command"
                                                       : "no command matches that");
            }
        } else {
            mutedText("The command registry is not running");
        }
    }
    ImGui::End();
    ImGui::PopStyleVar();
}

} // namespace zephyr::ui
