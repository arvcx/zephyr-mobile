#pragma once

// Per-action pacing: a minimum interval plus jitter, per kind of action.
//
// Why this exists: twenty bots that each act every 500ms produce a burst
// pattern the server can see and attribute. Jitter is not decoration — it is
// what stops every bot in the fleet from being distinguishable from the same
// bot. Mori (src/bot/core.rs) sleeps a flat place_delay after every action and
// therefore synchronises its whole fleet; we randomise instead.
//
// The pacer never blocks. `allow()` answers "may this go out now" and, when the
// answer is yes, records the send and rolls the next deadline. A caller that is
// refused gets an error carrying `retry_after_ms` and decides what to do — the
// automation tick returns Waiting, the synchronous API hands the error up.

#include <array>
#include <cstdint>
#include <mutex>
#include <string_view>

#include "Core/Error.hpp"
#include "Core/Json.hpp"

namespace zephyr::bot {

using core::Result;

/// The actions the server rate limits. Grouped by what the server counts, not
/// by what the UI calls them: Walk is every movement packet including the steps
/// inside walkTo, Tile is place/punch/collect, Chat is `say`, Inventory is
/// drop/wear, Warp is a world transition.
///
/// Warp gets its own clock rather than riding on Walk because the thing being
/// limited is a different thing: a burst of `join_request`s is world changes,
/// not movement, and reusing Walk's 500ms would let a rotation loop ask for a
/// new world twice a second.
enum class ActionKind : uint8_t {
    Walk = 0,
    Tile,
    Chat,
    Inventory,
    Warp,
    Dialog,
    Count,
};

const char* toString(ActionKind kind) noexcept;
Result<ActionKind> actionKindFromString(std::string_view value);

class ActionPacer {
public:
    struct Settings {
        uint32_t walkMs = 500;        ///< GTBot-JS walk_ms default
        uint32_t tileMs = 150;        ///< Lucifer-style default pacing
        uint32_t chatMs = 900;
        uint32_t inventoryMs = 300;
        /// World transitions. Deliberately the slowest clock: each one is a
        /// full world load on the server side, and a fleet warping on the same
        /// tick is the traffic shape that looks like abuse.
        uint32_t warpMs = 3000;
        /// Added on top of the base, uniformly in [0, jitterMs]. The whole
        /// point: two bots with identical settings must not fire identically.
        uint32_t jitterMs = 250;
    };

    ActionPacer() { seedFromEntropy(); }

    void setSettings(Settings settings) {
        const std::lock_guard lock(mutex_);
        settings_ = settings;
    }
    [[nodiscard]] Settings settings() const {
        const std::lock_guard lock(mutex_);
        return settings_;
    }

    [[nodiscard]] static core::JsonValue toJson(const Settings& settings);
    [[nodiscard]] static Settings settingsFromJson(const core::JsonValue& value);

    /// The earliest time this kind may next be sent. A caller that wants to
    /// wait (the automation tick) reads this instead of keeping its own timer,
    /// so the delay and the jitter cannot drift apart.
    [[nodiscard]] uint64_t readyAt(ActionKind kind) const {
        const std::lock_guard lock(mutex_);
        return readyAt_[static_cast<size_t>(kind)];
    }

    /// True when the action may go out now. On true the deadline is moved to
    /// now + delay + jitter, so the jitter is rolled per action rather than
    /// fixed for a run.
    [[nodiscard]] bool allow(ActionKind kind, uint64_t nowMs);

    /// The delay that was rolled for the last allowed action, jitter included.
    [[nodiscard]] uint32_t lastDelayMs() const {
        const std::lock_guard lock(mutex_);
        return lastDelayMs_;
    }
    [[nodiscard]] uint64_t allowed() const {
        const std::lock_guard lock(mutex_);
        return allowed_;
    }
    [[nodiscard]] uint64_t refused() const {
        const std::lock_guard lock(mutex_);
        return refused_;
    }
    /// Clears the deadlines, so a reconnect is not blocked by the pacing of the
    /// session that just died.
    void reset(uint64_t nowMs);

    /// Deterministic tests need reproducible jitter. Production never calls it.
    void setSeedForTesting(uint64_t seed);

private:
    void seedFromEntropy() noexcept;
    [[nodiscard]] uint32_t baseMs(ActionKind kind) const noexcept;
    /// xorshift64: one line, no dependency, and a seeded stream is testable.
    [[nodiscard]] uint64_t nextRandom() noexcept;

    mutable std::mutex mutex_;
    Settings settings_{};
    std::array<uint64_t, static_cast<size_t>(ActionKind::Count)> readyAt_{};
    uint64_t rng_ = 0x9E3779B97F4A7C15ULL;
    uint32_t lastDelayMs_ = 0;
    uint64_t allowed_ = 0;
    uint64_t refused_ = 0;
};

} // namespace zephyr::bot
