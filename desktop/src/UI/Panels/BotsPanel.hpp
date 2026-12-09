#pragma once

// Bot manager panel: creation form, list table and bulk actions.

#include <array>
#include <cstdint>
#include <memory>
#include <mutex>
#include <optional>
#include <string>
#include <utility>
#include <unordered_set>
#include <vector>

#include "Network/Socks5UdpRelay.hpp"
#include "Bot/BotSettingsPreset.hpp"
#include "UI/Login/BrowserSignIn.hpp"
#include "UI/Login/GoogleSignIn.hpp"
#include "UI/Login/WebView2Runtime.hpp"
#include "UI/PanelContext.hpp"

namespace zephyr::bot {
struct BotConfig;
}

namespace zephyr::ui {

class BotDetailPanel;

class BotsPanel {
public:
    void draw(PanelContext& context, BotDetailPanel* detail);

private:
    void drawWorkspace(PanelContext& context, BotDetailPanel* detail);
    void drawCreateForm(PanelContext& context);
    void drawBulkTokens(PanelContext& context);
    void drawSettingsPreview(PanelContext& context);

    /// Asks the task pool whether the configured proxy can carry ENet, and
    /// records the answer for the frame that follows.
    void startProxyProbe(core::AppContext& app);
    /// Reads the probe result. Separate from the worker that writes it, because
    /// the draw call is on the UI thread and the probe runs on the task pool.
    [[nodiscard]] std::pair<bool, std::string> proxyProbeResult() const;

    /// Fetches the dashboard's Google entry URL on the task pool, then opens
    /// the WebView2 sign-in pane with it. The URL is live server data, which is
    /// why the fetch and the pane start are two steps.
    void startGoogleSignIn(core::AppContext& app);
    void resetGoogleSignIn();

    /// Creates a bot from the form's current state and clears it on success.
    /// Shared by the Create button and the automatic Google flow, so the two
    /// cannot drift. Returns the create status; a failure is toasted here.
    core::Status performCreate(core::AppContext& app, PanelContext& context);
    bool readClientOverrides(bot::BotConfig& config);

    std::string name_;
    std::string username_;
    std::string password_;
    std::string world_ = "FARM";
    std::string serverOverride_;
    std::string clientProtocol_;
    std::string clientMac_;
    std::string clientRid_;
    std::string clientWk_;
    int clientPlatform_ = 0;

    /// Which sign-in the form is offering. Legacy is the Grow ID + password web
    /// handshake; Google drives the embedded browser; Token pastes an ltoken a
    /// user obtained elsewhere.
    enum class LoginMode : int { Legacy = 0, Google, Token };
    int loginMode_ = 0;

    /// The Google account credentials the user types for auto-fill. Stored in
    /// SecureStorage when the bot is created, never in bots.json, and cleared
    /// from this panel as soon as the bot is made.
    std::string googleEmail_;

    /// A manually pasted ltoken.
    std::string manualLtoken_;
    std::vector<char> bulkTokens_{'\0'};
    std::string bulkPreview_;

    // Per-bot proxy. Set on the creation form and copied into BotConfig.
    std::string proxyHost_;
    uint16_t proxyPort_ = 0;
    std::string proxyUser_;
    std::string proxyPass_;

    /// Probe state. Guarded because the probe runs on a task-pool thread while
    /// the frame loop reads it.
    mutable std::mutex probeMutex_;
    bool proxyProbePending_ = false;
    bool proxyProbeOk_ = false;
    std::string proxyProbeDetail_;

    bool rememberCredentials_ = true;
    bool showPassword_ = false;
    std::string filter_;

    /// The bot id whose Remove button is armed for a second press, or 0.
    ///
    /// Deleting a bot destroys the credential SecureStorage holds under its key,
    /// so it takes two presses and the arm belongs to one row: a single shared
    /// flag would let a click on row A's Remove be confirmed by row B's.
    uint32_t removalArmed_ = 0;

    /// The last create failure, kept so it stays on the form instead of flashing
    /// for the one frame the click was processed on. Cleared on the next
    /// successful create or a new attempt.
    std::string createError_;

    /// The Google sign-in. A WebView2 pane runs when the Runtime is installed;
    /// otherwise a spawned Chromium drives the same flow through its debugger.
    /// `signInStatus_` is the line the form shows while the browser is open or
    /// after it finished; the token itself only survives long enough to be
    /// written to SecureStorage and attached to the bot being created or edited,
    /// and is never kept in a member.
    std::unique_ptr<SignInBackend> signInBackend_;

    /// Lazily creates (once) the backend the machine supports and returns it.
    SignInBackend* ensureSignIn();

    std::string signInStatus_;
    std::string pendingGoogleToken_;
    bool googleAttemptActive_ = false;
    /// The GrowID a Google sign-in is creating.
    ///
    /// Before the pane opens, this is the name it will submit when the account
    /// has no Growtopia account yet (`generateGrowId`), or the Grow ID typed
    /// into the form. After the sign-in, it is the name the pane reported it
    /// actually submitted, so the bot is named the account's real GrowID instead
    /// of the Google email. Empty when the account already had one.
    std::string googleAccountName_;
    /// The failure detail already toasted. A failed sign-in stays failed until the
    /// next one starts, so without this the toast repeated every frame.
    std::string googleReportedFailure_;
    /// The dashboard's Google URL, fetched on the task pool and consumed by the
    /// next frame, which starts the pane. Guarded because the fetch is async.
    mutable std::mutex googleUrlMutex_;
    std::string pendingGoogleUrl_;
    bool googleUrlPending_ = false;
    uint64_t googleUrlRequest_ = 0;
    /// Forces the Google URL fetch to go direct, ignoring the Add-bot proxy
    /// field and the pool. The escape hatch for an IP that the proxies cannot fix
    /// and a proxy that the form cannot reach.
    bool googleUseDirect_ = false;
    /// Set once the panel has read its settings from the configuration file.
    bool settingsSeeded_ = false;

    struct ReconnectBatchProgress {
        std::mutex mutex;
        bool running = false;
        size_t completed = 0;
        size_t total = 0;
        size_t failed = 0;
        std::string current;
    };
    std::unordered_set<uint32_t> batchSelection_;
    std::optional<bot::BotSettingsPreset> copiedSettings_;
    bot::BotSettingsPreset settingsPreset_;
    std::vector<uint32_t> settingsTargets_;
    std::string settingsSource_;
    std::array<bool, 5> settingsGroups_{};
    std::shared_ptr<ReconnectBatchProgress> reconnectBatch_ =
        std::make_shared<ReconnectBatchProgress>();

    /// Armed while the batch-delete confirmation popup is showing.
    bool confirmDeleteOpen_ = false;
    std::vector<uint32_t> pendingDeleteIds_;
};

} // namespace zephyr::ui
