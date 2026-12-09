#include "Bot/BanwaveConnectionManager.hpp"

#include "Bot/BotManager.hpp"
#include "Core/Logger.hpp"

namespace zephyr::bot {
namespace {

constexpr const char* kSubsystem = "bot.banwave";

bool isSuspended(const BotSnapshot& snap) {
    return snap.state == BotState::Banned || snap.loginHoldKind == "banned";
}

} // namespace

BanwaveConnectionManager& BanwaveConnectionManager::instance() {
    static BanwaveConnectionManager manager;
    return manager;
}

bool BanwaveConnectionManager::isTripState(const std::string& state) {
    return state == "SUSPECTED_BANWAVE" || state == "ELEVATED_ACTIVITY";
}

bool BanwaveConnectionManager::isRecoverySignal(const MonitorConfig& config,
                                                const MonitorStatus& status) {
    if (!config.autoReconnect || !status.ok) {
        return false;
    }
    if (status.state == "RECOVERING") {
        return true;
    }
    // A fresh drop at or below the minimum is a live, valid all-clear. A drop
    // that is not available (no baseline) is not.
    return status.dropAvailable && status.playerDropPercent <= config.minThreshold;
}

size_t BanwaveConnectionManager::armedCount() const { return stoppedByMonitor_.size(); }

void BanwaveConnectionManager::resetForTesting() {
    stoppedByMonitor_.clear();
    optedOut_.clear();
    tripped_ = false;
    resumeAtMs_ = 0;
}

void BanwaveConnectionManager::resumeAll(BotManager& bots) {
    const std::vector<BotSnapshot> snaps = bots.snapshots();
    for (const uint32_t id : stoppedByMonitor_) {
        // A suspended account is never started, even on an explicit resume: the
        // server would refuse it, and retrying a suspended login is what turns
        // a suspension into a lock.
        bool suspended = false;
        for (const BotSnapshot& s : snaps) {
            if (s.id == id && isSuspended(s)) {
                suspended = true;
                break;
            }
        }
        if (!suspended) {
            static_cast<void>(bots.start(id));
        }
    }
    stoppedByMonitor_.clear();
    optedOut_.clear();
    tripped_ = false;
    resumeAtMs_ = 0;
}

void BanwaveConnectionManager::tick(BotManager& bots, const MonitorConfig& config,
                                    const MonitorStatus& status, uint64_t nowMs) {
    if (!config.enabled) {
        // Turning the monitor off is not a resume: the user must still decide
        // what happens to the bots it had stopped. Clear the arm set so a later
        // re-enable does not silently reconnect stale ids.
        stoppedByMonitor_.clear();
        optedOut_.clear();
        tripped_ = false;
        return;
    }

    const std::vector<BotSnapshot> snaps = bots.snapshots();

    // Forget any bot the monitor no longer owns: removed, suspended (a
    // suspended account is never reconnected), or back online. A bot that comes
    // back online while a trip is in force can only be one the user restarted
    // by hand, so it is remembered as opted-out and left alone for this trip.
    for (auto it = stoppedByMonitor_.begin(); it != stoppedByMonitor_.end();) {
        const BotSnapshot* snap = nullptr;
        for (const BotSnapshot& s : snaps) {
            if (s.id == *it) {
                snap = &s;
                break;
            }
        }
        const bool gone = snap == nullptr;
        const bool online = snap != nullptr && isOnline(snap->state);
        const bool suspended = snap != nullptr && isSuspended(*snap);
        if (gone || online || suspended) {
            if (online && !suspended) {
                optedOut_.insert(*it);
            }
            it = stoppedByMonitor_.erase(it);
        } else {
            ++it;
        }
    }

    // Trip: a fresh, valid drop at or above the maximum, in a state that implies
    // live activity. An unavailable endpoint never trips.
    if (config.autoDisconnect && status.ok && status.dropAvailable &&
        status.playerDropPercent >= config.maxThreshold && isTripState(status.state)) {
        for (const BotSnapshot& snap : snaps) {
            if (!isOnline(snap.state) || isSuspended(snap) || optedOut_.count(snap.id) != 0) {
                continue; // nothing to disconnect, a suspended account, or the user's
            }
            if (bots.stop(snap.id).isOk()) {
                stoppedByMonitor_.insert(snap.id);
            }
        }
        if (!tripped_) {
            LUM_WARN(kSubsystem, "banwave drop %.2f%%: holding %zu bot(s) offline",
                     status.playerDropPercent, stoppedByMonitor_.size());
        }
        tripped_ = true;
        resumeAtMs_ = nowMs + static_cast<uint64_t>(config.recoveryCooldownSeconds) * 1000u;
        return;
    }

    // Recover: only the backend's own all-clear, and only after the cooldown.
    if (!isRecoverySignal(config, status) || stoppedByMonitor_.empty()) {
        return;
    }
    if (nowMs < resumeAtMs_) {
        return;
    }
    for (const uint32_t id : stoppedByMonitor_) {
        static_cast<void>(bots.start(id));
    }
    stoppedByMonitor_.clear();
    optedOut_.clear();
    tripped_ = false;
    resumeAtMs_ = 0;
}

} // namespace zephyr::bot
