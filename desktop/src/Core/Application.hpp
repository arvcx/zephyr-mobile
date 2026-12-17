#pragma once

// Application lifecycle.
//
// Initialisation order follows the architecture document:
//
//   Application → Config → Logger → Network → Protocol → Proxy → BotManager
//                → LuaManager → UI
//
// The engine half lives here; the UI drives rendering by calling tick() from
// its frame loop, so Application never depends on ImGui.

#include <atomic>
#include <chrono>
#include <cstdint>
#include <memory>
#include <mutex>
#include <string>
#include <vector>

#include "Core/AppContext.hpp"
#include "Core/DiscordPresence.hpp"
#include "Core/Error.hpp"

namespace zephyr::core {

struct StartupOptions {
    std::string configPath;
    std::string storageRoot;
    bool startBots = false;
    bool loadScripts = true;
    std::vector<std::pair<std::string, std::string>> overrides;
};

struct ShutdownReport {
    uint64_t uptimeMs = 0;
    uint64_t frames = 0;
    size_t bots = 0;
    uint64_t logRecords = 0;
    std::vector<std::string> errors;
};

class Application {
public:
    Application();
    ~Application();

    Application(const Application&) = delete;
    Application& operator=(const Application&) = delete;

    /// Boots every subsystem. Safe to call once.
    Status startup(const StartupOptions& options = {});

    /// Per frame work: drains deferred events, ticks managers, updates rates.
    /// Call this from the UI frame loop, or from a headless loop.
    void tick(double deltaSeconds);

    /// Runs the frame loop for `duration` with no window, then drains the task
    /// pool. This is what makes an asynchronous result observable: a bot
    /// login is queued by `bots start` and only exists some seconds later, so
    /// anything that has to read it back needs a way to wait.
    void pumpFor(std::chrono::milliseconds duration);

    /// Stops everything in reverse order and flushes the log.
    ShutdownReport shutdown();

    [[nodiscard]] bool running() const;
    [[nodiscard]] AppContext& context() noexcept { return context_; }
    [[nodiscard]] const AppContext& context() const noexcept { return context_; }
    [[nodiscard]] const StartupOptions& options() const noexcept { return options_; }

    /// Requests a graceful exit; the frame loop stops after the current frame.
    void requestExit() { context_.runtime.requestExit(); }
    [[nodiscard]] bool exitRequested() const { return context_.runtime.exitRequested(); }

private:
    /// Whether a license heartbeat is due, and starts one if so.
    ///
    /// Runs on the task pool, never on the frame thread: it performs HTTP. The
    /// frame only decides whether to schedule it, so a slow or unreachable
    /// server costs one task rather than a stalled frame.
    void maybeHeartbeatLicense();

    /// Starts the Discord Rich Presence worker if it is configured.
    ///
    /// Separate from the frame pump on purpose: a missing application id or a
    /// closed Discord client must not delay the first frame, so the only work
    /// done here is reading config and handing the id to the worker thread.
    void startDiscordPresence();

    /// Feeds the current bot state to the presence.
    ///
    /// Cheap enough to call every frame — it compares against the last value and
    /// sends nothing when nothing changed — and it samples BotManager's snapshot
    /// rather than the bots themselves, so no bot lock is held across IPC work.
    void updateDiscordPresence();

    /// Drives the Global Banwave Monitor: refreshes the collector's credentials
    /// on a coarse cadence, feeds it the per-bot connection state, submits a
    /// telemetry flush/status poll to the task pool, and lets the connection
    /// manager apply the protective disconnect/reconnect policy.
    ///
    /// Cheap per frame: the HTTP work happens on the pool, and the credential
    /// reads (which touch the secrets file) are gated behind a timer.
    void updateBanwaveMonitor();

public:

    /// Aggregate status for the dashboard and the status bar.
    [[nodiscard]] std::string statusLine() const;
    [[nodiscard]] std::vector<std::pair<std::string, std::string>> dashboardStats() const;

private:
    Status setupLogging();
    void wireConfigListeners();

    AppContext context_;
    StartupOptions options_;
    EventBus::Subscription clientIdentitySubscription_;
    bool started_ = false;
    uint64_t lastFrameMs_ = 0;
    /// Uptime at which the next license heartbeat is due. Zero means "not
    /// scheduled", which is the state before a license has been activated.
    uint64_t nextHeartbeatMs_ = 0;
    /// Next integrity re-check, on the steady uptime clock.
    uint64_t nextIntegrityCheckMs_ = 0;
    /// True while a heartbeat is in flight, so a slow server cannot produce a
    /// queue of overlapping requests.
    std::atomic<bool> heartbeatInFlight_{false};

    /// Next refresh of the monitor's credentials/server, on the uptime clock.
    uint64_t nextMonitorRefreshMs_ = 0;
    /// Cached monitor credentials, refreshed on the cadence above. The secrets
    /// file is read here rather than every frame.
    std::string monitorCode_;
    std::string monitorMachineId_;
    std::string monitorServer_;
    /// Null until configured, and stays null when no application id is set.
    std::unique_ptr<DiscordPresence> presence_;

    /// Last process-CPU sample, so the dashboard can show a *realtime* figure:
    /// CPU time used since the previous sample divided by the wall-clock time
    /// between samples. Mutable because the sample is taken in the const
    /// dashboardStats() accessor.
    mutable double lastCpuSeconds_ = 0.0;
    /// Smoothed realtime CPU percentage, so the tile does not flicker between
    /// 0 and a spike on the scheduler's coarse CPU-accounting tick.
    mutable double lastCpuPercent_ = 0.0;
    mutable std::chrono::steady_clock::time_point lastCpuSample_{};
};

} // namespace zephyr::core
