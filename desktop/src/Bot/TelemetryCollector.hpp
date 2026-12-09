#pragma once

// Global Banwave Monitor telemetry.
//
// One collector per Zephyr process, not per bot: the global Growtopia online
// count is a property of the game, and a hundred bots standing in one world
// would otherwise report a hundred correlated copies the backend aggregator
// would treat as independent sensors.
//
// The collector never sends a password, a login token, a proxy credential, a
// device fingerprint or a raw packet. It sends the global online count each bot
// heard, the global suspension broadcasts, and each bot's own connection state.

#include <atomic>
#include <cstdint>
#include <deque>
#include <mutex>
#include <optional>
#include <string>
#include <string_view>
#include <unordered_map>
#include <vector>

#include "Network/HttpClient.hpp"

namespace zephyr::core {
class TaskManager;
}

namespace zephyr::bot {

/// The user's Banwave Monitor preferences (config section `monitor`).
struct MonitorConfig {
    bool enabled = false;
    bool autoDisconnect = false;
    bool autoReconnect = false;
    /// A drop at or above `maxThreshold` is the protective-disconnect trigger;
    /// `minThreshold` is the point a tripped fleet may reconnect.
    double minThreshold = 0.00;
    double maxThreshold = 0.60;
    int recoveryCooldownSeconds = 60;
    /// Anonymous per-install id, so the backend can count unique clients
    /// without any device identifier. Generated once and persisted.
    std::string clientId;
};

/// The latest backend status, cached for the UI and the connection manager.
struct MonitorStatus {
    /// True when the backend answered this poll.
    bool ok = false;
    std::string state = "MONITORING_UNAVAILABLE";
    std::string confidence = "low";
    std::string freshness = "unavailable";
    std::string message;
    int64_t playersOnline = 0;
    int64_t previousOnline = 0;
    double playerDropPercent = 0.0;
    bool dropAvailable = false;
    int64_t uniqueSuspensions = 0;
    int64_t uniqueWorldNukes = 0;
    /// Distinct fresh client instances reporting, across every client version:
    /// one instance with many bots counts once.
    int64_t onlineClients = 0;
    /// Fresh bot samples reported to the monitor. Missing on older backends.
    int64_t reportingBots = -1;
    /// The last honest player-drop percentage, kept across outages/restarts.
    double lastBanRate = 0.0;
    int64_t lastBanAt = 0;
    int64_t updatedAt = 0;
    /// Official-site cross-check (public growtopiagame.com reading, or the
    /// mirror that republishes it). Reference only; never feeds the drop.
    /// officialStatus is "up" | "maintenance" | "unknown".
    std::string officialStatus = "unknown";
    int64_t officialPlayers = 0;
    bool officialFresh = false;
    int64_t officialCheckedAt = 0;
    /// Which source answered: "growtopiagame.com" | "northgems.net" | "".
    std::string officialSource;
    /// Last transport/HTTP failure, empty when the backend answered.
    std::string backendError;
};

/// Folds a `/v1/monitor/status` body (or a telemetry reply's `status`
/// sub-object) into a `MonitorStatus`. `ok` is set; `backendError` is not.
/// Returns nullopt when `body` is not a JSON object. Kept free so the parse is
/// testable without an HTTP round trip.
std::optional<MonitorStatus> parseMonitorStatus(std::string_view body);

/// Parses the global online count from a server console line, or returns
/// nullopt when the line is not one. `stripped` must have colour codes removed.
///
/// Verified against a live capture (GrowTrace trace-20261030-181823):
///   "World NAME entered.  There are 0 other people here, 80,337 online."
///   "Where would you like to go? (80,603 online)"
/// The count is the contiguous run of digits and commas immediately before the
/// last " online", so the first form's "0 other people here" is never the pick.
std::optional<int64_t> parseGlobalOnlineCount(std::string_view stripped);
[[nodiscard]] bool isGameBroadcast(std::string_view stripped);
class TelemetryCollector {
public:
    /// The process-wide instance. A function-local static, so the first call
    /// happens after `main` and there is no static-init order problem. `ponytail:`
    /// a singleton keeps the Bot producers from threading a pointer through the
    /// whole engine; if a second consumer ever needs an independent collector,
    /// give AppContext the instance and delete this accessor.
    static TelemetryCollector& instance();

    TelemetryCollector(const TelemetryCollector&) = delete;
    TelemetryCollector& operator=(const TelemetryCollector&) = delete;

    // -- producers, called from bot code. Cheap, thread-safe, no allocation
    //    beyond one string copy per suspension. ---------------------------------

    void noteOnlineCount(uint32_t botId, int64_t online);
    void noteSuspension(std::string text);
    void noteBroadcast(std::string_view rawText);
    void noteBotState(uint32_t botId, std::string state, bool suspended);

    // -- driven by Application -----------------------------------------------

    /// Refreshes the credentials and settings. Called each frame; a no-op when
    /// nothing changed.
    void configure(const MonitorConfig& config, std::string code, std::string machineId,
                   std::string serverBase);

    /// If a flush or a status poll is due, submits it to the task pool. Never
    /// blocks and never performs HTTP on the calling thread.
    void tick(core::TaskManager& tasks);
    void requestStatus(core::TaskManager& tasks);

    [[nodiscard]] MonitorStatus status() const;

    /// Test hook: drops every queued sample, event and cached status.
    void resetForTesting();
    [[nodiscard]] size_t pendingBroadcastsForTesting() const;

private:
    TelemetryCollector() = default;
    void noteEvent(std::string text, bool broadcast, std::string_view rawText = {});

    struct QueuedEvent {
        std::string text;
        bool broadcast;
        int64_t at;
        std::string rawText;

        bool sameMessage(const QueuedEvent& other) const {
            return broadcast == other.broadcast && text == other.text;
        }
    };

    void flushNow(std::string serverBase);  // runs on the task pool
    void pollNow(std::string serverBase);   // runs on the task pool

    /// Folds a `/v1/monitor/status` body (or the `status` sub-object of a
    /// telemetry reply) into `status_`.
    void absorbStatusBody(const std::string& body, bool transportOk);

    mutable std::mutex mutex_;
    // Latest online count per bot, and which entries changed since the last
    // successful send. The dirty set is only cleared once a send succeeds, so a
    // failed flush is retried rather than silently dropped.
    std::unordered_map<uint32_t, int64_t> online_;
    std::unordered_map<uint32_t, int64_t> onlineDirty_;
    // Suspension broadcasts. Bounded; deduplicated against what is already
    // queued. (The backend also dedups by fingerprint; this is the local half.)
    std::deque<QueuedEvent> events_;
    static constexpr size_t kMaxQueuedEvents = 500;
    // Per-bot connection state, dirty only on change.
    std::unordered_map<uint32_t, std::pair<std::string, bool>> botStates_;
    std::unordered_map<uint32_t, std::pair<std::string, bool>> stateDirty_;

    MonitorConfig config_;
    std::string code_;
    std::string machineId_;
    std::string serverBase_;

    MonitorStatus status_;

    uint64_t nextFlushMs_ = 0;
    uint64_t nextPollMs_ = 0;
    std::atomic<bool> flushInFlight_{false};
    std::atomic<bool> pollInFlight_{false};

    // The collector owns its HTTP client so telemetry never contends with the
    // shared client's cookie jar (license and updates use that one).
    net::HttpClient http_;
};

} // namespace zephyr::bot
