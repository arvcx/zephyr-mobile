#pragma once

// A process-wide gate in front of the Growtopia web login.
//
// Why this exists, concretely: the login server soft-blocks an account that logs
// in too often, and a soft block retried hard enough becomes a 24 hour hard lock
// on the *account*. Fifty bots started at once is exactly the traffic pattern
// that triggers it. The pacing therefore has to be shared across bots rather than
// living inside one bot's reconnect loop, because what the server counts is per
// account and, in practice, per IP.
//
// The policy is the one GTBot-JS converged on (src/lib/bot_auth.js), and its own
// AGENTS.md warns against making it more aggressive:
//
//   * Attempts are serialised: one login at a time, the rest wait their turn.
//   * Two failures cost 3 s before the next try, from the third onwards 15 s.
//   * After 8 transient failures the account is given up on for this cycle.
//   * A soft block waits 60 s and counts as a strike. Three strikes and the
//     account is abandoned rather than retried, because the fourth attempt is
//     what turns a soft block into a hard lock.
//
// `Exhausted` and `WrongCredentials` are terminal and are never retried: they
// are answers, not transient failures, and retrying either is how a bot locks an
// account it simply has the wrong password for.
//
// Waits are expressed as a "not before" instant rather than a sleep held across
// the lock, so `reset()` can release every waiter during shutdown instead of
// leaving a bot thread parked for a minute. The clock is injected so the whole
// schedule is testable without real waiting.

#include <chrono>
#include <condition_variable>
#include <cstdint>
#include <functional>
#include <memory>
#include <mutex>
#include <string>
#include <unordered_map>

#include "Game/Net/GrowtopiaLogin.hpp"

namespace zephyr::bot {

/// The real clock, and a wait that yields until the deadline or the predicate.
/// Declared before the class so the defaults below can name them.
std::chrono::steady_clock::time_point systemNow();
void waitOnCondition(std::unique_lock<std::mutex>& lock,
                     std::chrono::steady_clock::time_point deadline,
                     const std::function<bool()>& done);

/// Now, in whatever time base the gate is driven by. Replaced in tests.
using ClockFn = std::function<std::chrono::steady_clock::time_point()>;
/// Waits until `deadline`, or until the predicate says to stop early. Replaced
/// in tests so a 15 s backoff is verified instantly.
using WaitFn = std::function<void(std::unique_lock<std::mutex>&, std::chrono::steady_clock::time_point,
                                  const std::function<bool()>&)>;

/// Why the gate let the attempt start, or refused it.
enum class LoginGateDecision : uint8_t {
    /// Go. `acquire` already waited as long as the policy required.
    Proceed = 0,
    /// Go, after waiting out a soft block.
    ProceedAfterSoftBlock,
    /// The account answered terminally. Do not retry.
    RefuseFatal,
    /// Too many transient failures. Give up and report.
    RefuseExhausted,
    /// Too many soft blocks. Give up and report.
    RefuseSoftBlocked,
    /// The caller was stopped while it waited. Nothing was spent: no attempt is
    /// counted, `busy_` is untouched and the next caller still gets its turn.
    Cancelled,
};

[[nodiscard]] const char* toString(LoginGateDecision decision) noexcept;

/// Turns what a web handshake reported into the gate's five-way outcome.
///
/// `classified` is `LoginFailure` from the login page itself; a value that is
/// neither `None` nor `Other` wins, because it is already an answer. `None` is
/// deliberately NOT propagated from the caller's default: the gate reads it as
/// "this login worked" and clears every counter, so a failure path that forgot
/// to classify itself would erase the sign of a real soft block. Only
/// `rate_limited` and `too_many_logins` become the 60 second soft-block
/// treatment -- maintenance, 2FA and a required update are refusals of a
/// different kind, and charging them the soft-block wait would make the gate
/// lock itself after three server restarts.
[[nodiscard]] game::LoginFailure gateFailureFor(game::LoginFailure classified,
                                               const game::LoginCooldown& refusal);

/// Snapshot for the UI, so a user can see why a bot is not logging in.
struct LoginGateStats {
    uint32_t attempts = 0;
    uint32_t transientFailures = 0;
    uint32_t softBlocks = 0;
    uint32_t fatalFailures = 0;
    uint64_t totalWaitMs = 0;
};

/// Serialises and paces every web login in the process.
///
/// One shared instance is the design, not an optimisation: a per-bot gate would
/// let N bots each log in at the rate one bot is allowed, which is the exact
/// failure this class exists to prevent.
class LoginGate {
public:
    struct Policy {
        /// Consecutive transient failures tolerated before the account is
        /// given up on for this cycle.
        uint32_t maxTransientAttempts = 8;
        /// Consecutive soft blocks tolerated before the account is abandoned.
        /// Three is the last one by design.
        uint32_t maxSoftBlockStrikes = 3;
        /// Wait after the first failures.
        std::chrono::seconds transientBackoff{3};
        /// Wait once the run of failures is long. Switched to from the third
        /// attempt onwards.
        std::chrono::seconds escalatedBackoff{15};
        /// How long to wait out a soft block. Lowering this trades account
        /// safety for a faster recovery; GTBot-JS warns against it explicitly.
        std::chrono::seconds softBlockBackoff{60};
    };

    LoginGate() = default;
    LoginGate(Policy policy, ClockFn clock, WaitFn wait);

    /// Blocks until this caller may attempt a login, applying the pacing the
    /// previous attempt left behind. Thread safe.
    ///
    /// `cancelled` is polled while waiting and is how a user's Stop reaches a
    /// login that is queued behind the gate: without it a stop pressed during a
    /// 60 s soft-block wait was invisible until the wait ended, so the bot went
    /// on to log in after the user had already said no.
    LoginGateDecision acquire(std::function<bool()> cancelled = {});

    /// Same gate, one lane per exit address. The key is the proxy a bot leaves
    /// from (`host:port:user`); direct sessions share the empty lane, which is
    /// this machine's own address. Two bots behind different proxies race in
    /// parallel -- the server counts one burst per IP, not per process -- while
    /// two bots on one proxy (or both direct) still serialise in one lane.
    LoginGateDecision acquire(const std::string& lane, std::function<bool()> cancelled = {});

    /// Records how an attempt ended. `failure` is what the handshake reported;
    /// `None` means it worked and the pacing state resets.
    void report(game::LoginFailure failure);
    /// The lane the matching `acquire` took. Must name the same lane the
    /// attempt acquired, or the wrong lane's turn is released.
    void report(const std::string& lane, game::LoginFailure failure);

    [[nodiscard]] LoginGateStats stats() const;

    /// Clears the pacing state and releases every waiter. Called on shutdown
    /// and when a user forces a fresh start.
    void reset();

private:
    [[nodiscard]] std::chrono::milliseconds backoffForAttempt(uint32_t attempt) const;

    /// One serialised lane of the gate: what used to be the whole gate, now
    /// per exit address.
    struct Lane {
        std::mutex mutex;
        std::condition_variable_any turn;
        /// True while an attempt is in flight, which is what serialises the
        /// lane's logins.
        bool busy = false;
        /// Bumped by reset() so a waiter can tell it was cancelled rather than
        /// merely given its turn.
        uint64_t generation = 0;
        /// The earliest instant the next attempt may start. Carries both the
        /// transient backoff and the soft-block wait, so there is one thing to
        /// check.
        std::chrono::steady_clock::time_point notBefore{};
        uint32_t transientFailures = 0;
        uint32_t softBlockStrikes = 0;
        uint32_t attempts = 0;
        uint32_t fatalFailures = 0;
        uint64_t totalWaitMs = 0;
    };
    [[nodiscard]] Lane& laneFor(const std::string& key);

    /// Sleeps until `deadline` unless reset() intervenes or the caller is
    /// cancelled. The lock is held by the caller on entry and on return.
    void waitUntil(Lane& lane, std::unique_lock<std::mutex>& lock,
                   std::chrono::steady_clock::time_point deadline,
                   const std::function<bool()>& cancelled);

    Policy policy_{};
    /// Defaulted to the real clock and a real condition wait rather than left
    /// empty: a default constructed gate is the production one (the shared
    /// instance has no injected dependencies), and an empty std::function here
    /// would be a bad_function_call on the first acquire.
    ClockFn clock_ = &systemNow;
    WaitFn wait_ = &waitOnCondition;

    mutable std::mutex lanesMutex_;
    std::unordered_map<std::string, std::shared_ptr<Lane>> lanes_;
};

} // namespace zephyr::bot
