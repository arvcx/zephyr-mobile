#pragma once

// Protective disconnect/reconnect driven by the global Banwave Monitor.
//
// This is deliberately conservative: it only ever touches bots that *it*
// disconnected. A bot the user stopped, a bot that was never online, a
// suspended account and a bot the user restarted by hand are all off limits.
// The whole point is to stop a fleet from hammering a server during a banwave,
// not to become a second, less predictable fleet autostart.
//
// It is a process-wide singleton for the same reason the collector is: the UI
// button and the frame driver need the same arm/resume state, and threading
// a second pointer through the whole engine buys nothing. `ponytail:` if a
// second independent policy is ever needed, give AppContext the instance and
// delete this accessor.

#include <cstdint>
#include <string>
#include <unordered_set>

#include "Bot/TelemetryCollector.hpp"

namespace zephyr::bot {

class BotManager;

class BanwaveConnectionManager {
public:
    static BanwaveConnectionManager& instance();

    BanwaveConnectionManager(const BanwaveConnectionManager&) = delete;
    BanwaveConnectionManager& operator=(const BanwaveConnectionManager&) = delete;

    /// One policy step. `nowMs` is the application uptime clock.
    ///
    /// Disconnects the fleet when a fresh, valid drop reaches the configured
    /// maximum and `autoDisconnect` is on; reconnects only those bots once the
    /// backend reports RECOVERING and the cooldown has elapsed. A missing or
    /// unavailable backend never trips a disconnect and never counts as a
    /// recovery — that asymmetry is the difference between protecting an
    /// account and locking out a user whose telemetry endpoint blinked.
    void tick(BotManager& bots, const MonitorConfig& config, const MonitorStatus& status,
              uint64_t nowMs);

    /// Manual resume: reconnects every bot the monitor stopped, right now,
    /// regardless of the backend state. Called from the Settings button.
    void resumeAll(BotManager& bots);

    /// How many bots are currently held disconnected by the monitor.
    [[nodiscard]] size_t armedCount() const;

    /// True while a protective disconnect is in force.
    [[nodiscard]] bool tripped() const { return tripped_; }

    /// A state that implies live activity this policy may act on.
    /// MONITORING_UNAVAILABLE, SERVER_UNAVAILABLE, INSUFFICIENT_DATA and
    /// MAINTENANCE never qualify: with no valid baseline a "drop" is noise, and
    /// disconnecting a fleet on noise is worse than the banwave it dodges.
    [[nodiscard]] static bool isTripState(const std::string& state);

    /// A signal the backend is healthy enough to reconnect the held fleet.
    /// Availability is *not* recovery: an unreachable endpoint leaves the
    /// recovered flag false, so a blink cannot masquerade as an all-clear.
    [[nodiscard]] static bool isRecoverySignal(const MonitorConfig& config,
                                               const MonitorStatus& status);

    void resetForTesting();

private:
    BanwaveConnectionManager() = default;

    std::unordered_set<uint32_t> stoppedByMonitor_;
    /// Bots the user restarted by hand while a trip was in force. Never
    /// re-stopped until the trip clears, because re-stopping them is exactly
    /// the "second autostart" this policy must not become.
    std::unordered_set<uint32_t> optedOut_;
    bool tripped_ = false;
    uint64_t resumeAtMs_ = 0;
};

} // namespace zephyr::bot
