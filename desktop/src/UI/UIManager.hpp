#pragma once

// UI manager: window, renderer, the single fixed host window, the login gate,
// page routing and the command palette. The UI only reads state and issues
// commands; every action goes through a manager.
//
// The renderer is D3D11 through WARP. GLFW is still the windowing and input
// layer -- it is asked for no graphics context at all, so it never touches
// opengl32.dll -- and there is no OpenGL anywhere in the app. See
// createRenderer() for why the software rasterizer is the target rather than a
// fallback.

#include <chrono>
#include <memory>
#include <optional>
#include <string>
#include <vector>

#include <GLFW/glfw3.h>
#include <imgui.h>

#include "Core/Error.hpp"
#include "Network/LicenseService.hpp"
#include "UI/Login/LoginController.hpp"
#include "UI/Login/LoginState.hpp"
#include "UI/Login/LoginView.hpp"
#include "UI/PanelContext.hpp"
#include "UI/Render/AtlasTextures.hpp"
#include "UI/Render/BrandLogo.hpp"
#include "UI/UIChrome.hpp"
#include "UI/UITheme.hpp"

struct ImGuiContext;

// The renderer's COM objects. Forward-declared so this header does not drag
// d3d11.h into every panel that includes it.
struct ID3D11Device;
struct ID3D11DeviceContext;
struct ID3D11RenderTargetView;
struct IDXGISwapChain;

namespace zephyr::core {
class Application;
} // namespace zephyr::core

namespace zephyr::commands {
class CommandRegistry;
} // namespace zephyr::commands

namespace zephyr::ui {

using core::Status;

class BotsPanel;
class FleetPanel;
class BotDetailPanel;
class ProxyPanel;
class WorldPage;
class PlayerPanel;
class ItemPanel;
class ScriptPanel;
class ConsolePanel;
class LicenseDialog;

class UIManager {
public:
    UIManager();
    ~UIManager();

    UIManager(const UIManager&) = delete;
    UIManager& operator=(const UIManager&) = delete;

    /// Creates the GLFW window and the ImGui context.
    Status initialize(core::Application& application);

    /// Builds the command registry used by the palette and the console panel.
    Status createCommandRegistry();

    /// Services window events and redraws when due. Returns false on close.
    bool renderFrame();

    void shutdown();

    bool shouldClose() const { return windowShouldClose_; }
    const char* windowTitle() const;
    const PanelContext& context() const { return context_; }
    PanelContext& context() { return context_; }

    void focusPage(Page page);
    void refreshTheme();
    void setThemePreset(zephyr::ui::ThemePreset preset);
    void applyPendingTheme();

private:
    friend struct UIManagerTestAccess;
    bool processInput();
    [[nodiscard]] bool foreground() const;
    [[nodiscard]] int frameLimit() const;
    void drawPage(Page page);
    void drawSettings();

    // -----------------------------------------------------------------------
    // Renderer
    //
    // Created once, released once. The order at shutdown is load-bearing: the
    // atlas cache holds shader resource views, so it is emptied before the ImGui
    // backend goes down, and the swap chain holds the window, so it is released
    // before the window is destroyed.
    // -----------------------------------------------------------------------

    /// Creates the device, the swap chain for `window_` and its render target.
    Status createRenderer();
    /// Makes the back buffer match the window's client area, recreating the
    /// render target when the size changed. A no-op on a size match, so it is
    /// called every frame to account for gate and workspace size changes.
    bool resizeBackBuffer();
    /// Releases the render target, the swap chain and the device, in that order.
    void releaseRenderer();
    /// Binds the render target, clears it to the given background, draws the ImGui
    /// frame that has just been built, and presents it. A dropped frame when the
    /// back buffer cannot match the window (a minimised window) is not an error.
    void presentFrame(float red, float green, float blue);
    void drawCommandPalette();
    void closeCommandPalette();
    void updateDpi();
    void buildTitle();
    /// The appearance.animate setting, read per frame so it takes effect on the
    /// frame it is changed rather than at the next theme rebuild.
    bool animationEnabled() const;
    /// Points the sprite cache at whatever install the app resolved, and
    /// applies the cache size. Called at startup and after the setting changes.
    void syncAssetRoot();
    /// Live license and update information shown on the Settings page.
    struct SettingsStatus {
        /// "v0.1.0 · dev", the version row.
        std::string version;
        std::string updateText;
        StatusKind updateKind = StatusKind::Neutral;
        bool updateClickable = false;
        std::string licenseText;
        std::string licenseExpiry;
        StatusKind licenseKind = StatusKind::Neutral;
    };
    [[nodiscard]] SettingsStatus settingsStatus() const;
    /// Opens a URL in the user's browser via the platform handler. No-op when the
    /// OS refuses, so a bad URL can never take the app down.
    void openExternalUrl(const char* url) const;
    /// Starts an update check if the manifest is configured and no check is
    /// already running.
    void requestUpdateCheck();
    void drawRecommendedUpdate();
    std::string promptedRelease_;

    // -----------------------------------------------------------------------
    // Window chrome
    //
    // The window is drawn without the OS title bar, so the tracking, the
    // minimise/maximise/close buttons and the edge grips are all here. The gate
    // is a small fixed dialog; once a license verifies the window grows to the
    // working size.
    // -----------------------------------------------------------------------

    /// The app-painted title bar: the product name on the left and the window
    /// buttons on the right. Drawn inside whichever host window is current.
    void drawTitleBar();
    /// Resizes and re-centres the window for the gate or for the
    /// working layout. A no-op when the requested layout is already in place.
    void setGatedLayout(bool gated);
    /// Grows the gate to the card height LoginView reported for the frame just
    /// drawn. The card grows with its error banner and its details expander, so
    /// a fixed gate window would clip the very controls that resolve the error.
    /// Growth only: a shrink would move the controls out from under a click that
    /// caused it. Capped to the monitor work area.
    void fitGateToCard();
    /// Centres a `width` x `height` window in the primary monitor's work area.
    void centerOnWorkArea(int width, int height, int& x, int& y) const;

    // -----------------------------------------------------------------------
    // Login gate
    //
    // The app refuses to show anything else until a license verifies, so these
    // own the state the gate draws and the one background job that changes it.
    // -----------------------------------------------------------------------

    /// Draws the sign in screen in place of the host window. The card itself is
    /// drawn by LoginView; this only owns the window and the title bar chrome.
    void drawLicenseGate();
    /// Reads license.activation_url and pushes it into the service and the login
    /// controller that shows it.
    void syncLicenseServer();
    /// The URL shown on the gate, and the message under the textbox when the
    /// server has not been reached yet.
    [[nodiscard]] std::string licenseServerUrl() const;

    core::Application* application_ = nullptr;
    PanelContext context_{};

    /// Borrowed services, so they are constructed after the context is known.
    /// Shared, not unique: a sign in in flight keeps the service alive even if
    /// the window closes before the HTTP request comes back.
    std::shared_ptr<net::LicenseService> licenseService_;

    GLFWwindow* window_ = nullptr;
    ImGuiContext* imguiContext_ = nullptr;
    std::optional<ThemePreset> pendingThemePreset_;

    /// .txt files dropped on the window since the last frame, in UTF-8. The
    /// GLFW drop callback appends; renderFrame hands them to the page that
    /// accepts imports (Proxy, Switch) and clears the list once drawn.
    std::vector<std::string> droppedFiles_;

    /// The renderer. Raw COM pointers rather than ComPtr: this header is included
    /// by panels, and the release order is written out explicitly in
    /// releaseRenderer() anyway, so a smart pointer would only hide it.
    ID3D11Device* d3dDevice_ = nullptr;
    ID3D11DeviceContext* d3dContext_ = nullptr;
    IDXGISwapChain* swapChain_ = nullptr;
    ID3D11RenderTargetView* renderTarget_ = nullptr;
    /// The back buffer size the render target was made for. Tracked here rather
    /// than read back from the swap chain so a resize is detected by one integer
    /// comparison instead of trusting GetDesc() to reflect ResizeBuffers().
    unsigned backBufferWidth_ = 0;
    unsigned backBufferHeight_ = 0;

    /// True while the window is the small fixed gate dialog.
    bool gatedLayout_ = false;
    /// Working geometry, remembered so leaving the gate restores the size the
    /// app would have opened at rather than a second guess.
    int workingWidth_ = 0;
    int workingHeight_ = 0;
    /// Screen-space cursor anchor for the manual title-bar drag, and whether one
    /// is live. The drag cannot use ImGui's MouseDelta: those coordinates are
    /// window-relative, so the moment the window moves under the cursor they
    /// invert and the two fight each other. An absolute anchor does not move
    /// when the window does, which is the whole point.
    bool dragAnchorValid_ = false;
    double dragAnchorScreenX_ = 0.0;
    double dragAnchorScreenY_ = 0.0;

    std::unique_ptr<commands::CommandRegistry> commands_;

    /// Sprite texture cache. Owned here because the D3D11 device it uploads into
    /// belongs to this class, and it has to be emptied while that device is still
    /// alive.
    AtlasTextures atlas_;

    /// The product mark in the top navigation bar. Uploaded into the same device
    /// as the atlas cache and released before it goes down.
    BrandLogo brandLogo_;
    BrandLogo proxyFlags_;

    std::unique_ptr<BotsPanel> bots_;
    std::unique_ptr<BotDetailPanel> botDetail_;
    std::unique_ptr<ProxyPanel> proxy_;
    std::unique_ptr<WorldPage> world_;
    /// The List page: the whole fleet in one table with its bulk actions and
    /// row menu. Distinct from BotsPanel, which creates and configures.
    std::unique_ptr<FleetPanel> fleet_;
    std::unique_ptr<PlayerPanel> players_;
    std::unique_ptr<ItemPanel> items_;
    std::unique_ptr<ScriptPanel> scripts_;
    std::unique_ptr<ConsolePanel> console_;
    /// The license popup the footer's summary line opens. A dialog and not a
    /// page, because PRD v0.1 §5 removes Settings from the nav and §12 puts
    /// license information in the footer.
    std::unique_ptr<LicenseDialog> licenseDialog_;

    std::string title_;
    std::string commandPaletteQuery_;

    /// True once a license verified, either from the store or from the gate.
    /// True when a heartbeat refused the license. Read through Application so the
    /// UI has one path to that answer rather than its own copy of it.
    bool licenseRefusedByServer() const;
    /// The server's own message, for the gate.
    [[nodiscard]] std::string licenseRefusalText() const;

    bool signedIn_ = false;
    /// The login screen, split into state, controller and view. The controller
    /// owns the async exchange; the view is a pure function of the state.
    login::LoginState loginState_{};
    login::LoginController loginController_{};
    login::LoginView loginView_{};

    Page page_ = Page::Bots;
    Page lastTool_ = Page::World;
    float dpiScale_ = 1.0f;
    /// 0 forces the first refreshTheme() to build the atlas.
    float fontScale_ = 0.0f;
    /// 0..1, the command palette's open amount. Eased, not a flag, so it can
    /// fade out after the request to close has already been handled.
    float paletteOpen_ = 0.0f;

    bool windowShouldClose_ = false;
    bool showCommandPalette_ = false;

    std::chrono::steady_clock::time_point lastFrameTime_{};
    std::optional<int> frameLimitEdit_;
};

} // namespace zephyr::ui
