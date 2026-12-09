#include "Bot/LoginGate.hpp"

#include <thread>

#include "Core/Logger.hpp"

namespace zephyr::bot {

namespace {

constexpr const char* kSubsystem = "bot.logingate";

} // namespace

std::chrono::steady_clock::time_point systemNow() {
    return std::chrono::steady_clock::now();
}

void waitOnCondition(std::unique_lock<std::mutex>& lock, std::chrono::steady_clock::time_point deadline,
                     const std::function<bool()>& done) {
    std::condition_variable_any any;
    // A bounded poll rather than a single wait_until: the predicate is what
    // releases us on reset(), and a condition_variable_any has no native
    // predicate overload, so the wait is cut short by the next tick.
    constexpr auto kTick = std::chrono::milliseconds(50);
    while (std::chrono::steady_clock::now() < deadline) {
        const auto slice = std::min(deadline, std::chrono::steady_clock::now() + kTick);
        any.wait_for(lock, slice - std::chrono::steady_clock::now());
        if (done()) {
            return;
        }
    }
}

const char* toString(LoginGateDecision decision) noexcept {
    switch (decision) {
    case LoginGateDecision::Proceed: return "proceed";
    case LoginGateDecision::ProceedAfterSoftBlock: return "proceed after soft block";
    case LoginGateDecision::RefuseFatal: return "refused: fatal";
    case LoginGateDecision::RefuseExhausted: return "refused: too many failures";
    case LoginGateDecision::RefuseSoftBlocked: return "refused: soft blocked";
    case LoginGateDecision::Cancelled: return "cancelled";
    }
    return "unknown";
}

game::LoginFailure gateFailureFor(game::LoginFailure classified, const game::LoginCooldown& refusal) {
    if (classified != game::LoginFailure::None && classified != game::LoginFailure::Other) {
        return classified;
    }
    if (refusal.kind == "rate_limited" || refusal.kind == "too_many_logins") {
        return game::LoginFailure::RateLimited;
    }
    if (refusal.kind == "wrong_credentials") {
        return game::LoginFailure::WrongCredentials;
    }
    return game::LoginFailure::Other;
}

LoginGate::LoginGate(Policy policy, ClockFn clock, WaitFn wait)
    : policy_(policy),
      clock_(clock ? std::move(clock) : ClockFn(&systemNow)),
      wait_(wait ? std::move(wait) : WaitFn(&waitOnCondition)) {}

std::chrono::milliseconds LoginGate::backoffForAttempt(uint32_t attempt) const {
    // The switch to the long wait happens from the third consecutive failure,
    // matching GTBot-JS: two quick retries clear a genuine blip without making
    // the caller wait on something that was never going to work.
    return attempt >= 3 ? std::chrono::duration_cast<std::chrono::milliseconds>(policy_.escalatedBackoff)
                        : std::chrono::duration_cast<std::chrono::milliseconds>(policy_.transientBackoff);
}

LoginGate::Lane& LoginGate::laneFor(const std::string& key) {
    std::lock_guard lock(lanesMutex_);
    auto& slot = lanes_[key];
    if (!slot) {
        slot = std::make_shared<Lane>();
    }
    return *slot;
}

void LoginGate::waitUntil(Lane& lane, std::unique_lock<std::mutex>& lock,
                          std::chrono::steady_clock::time_point deadline,
                          const std::function<bool()>& cancelled) {
    const auto started = clock_();
    const uint64_t generation = lane.generation;
    wait_(lock, deadline, [&lane, generation, &cancelled] {
        return lane.generation != generation || (cancelled && cancelled());
    });
    lane.totalWaitMs +=
        static_cast<uint64_t>(std::chrono::duration_cast<std::chrono::milliseconds>(
                                  clock_() - started)
                                  .count());
}

LoginGateDecision LoginGate::acquire(const std::string& key, std::function<bool()> cancelled) {
    Lane& lane = laneFor(key);
    std::unique_lock lock(lane.mutex);
    // The generation this caller queued under. reset() bumps it, which is how a
    // waiter learns it was cancelled rather than merely given its turn.
    const uint64_t queuedAt = lane.generation;
    const auto cancelledNow = [&cancelled] { return cancelled && cancelled(); };

    // Two things to wait for: the previous attempt must have finished, and any
    // pacing deadline must have passed. Either can change under us, so both are
    // re-checked on every wake. The deadline is clamped to a short poll so a
    // reset() does not have to wait out the rest of a 60 second soft block.
    for (;;) {
        if (cancelledNow()) {
            return LoginGateDecision::Cancelled;
        }
        if (lane.generation != queuedAt) {
            // reset() ran while queued; the old cycle is void, so start clean.
            lane.transientFailures = 0;
            lane.softBlockStrikes = 0;
            lane.notBefore = clock_();
            break;
        }
        const auto now = clock_();
        if (!lane.busy) {
            // Nobody else is logging in, so the only thing left to wait for is
            // the pacing deadline. The whole deadline is handed to the wait: the
            // wait itself is what has to stay responsive to reset(), and having
            // two places that slice the deadline invites them to disagree.
            if (now >= lane.notBefore) {
                break;
            }
            waitUntil(lane, lock, lane.notBefore, cancelled);
            continue;
        }
        // An attempt is in flight. There is no deadline to aim at, only the turn,
        // so a short poll is what notices the release.
        waitUntil(lane, lock, now + std::chrono::milliseconds(50), cancelled);
    }

    // Checked once more before the turn is taken: a stop that landed on the same
    // wake as the deadline must not buy an attempt.
    if (cancelledNow()) {
        return LoginGateDecision::Cancelled;
    }

    if (lane.transientFailures >= policy_.maxTransientAttempts) {
        LUM_WARN(kSubsystem, "refusing a login: %u consecutive failures (limit %u)",
                 lane.transientFailures, policy_.maxTransientAttempts);
        return LoginGateDecision::RefuseExhausted;
    }
    if (lane.softBlockStrikes >= policy_.maxSoftBlockStrikes) {
        // Deliberately not one more try. The soft block is the server asking for
        // space; a fourth attempt inside it is what escalates to a 24 hour lock.
        LUM_WARN(kSubsystem,
                 "refusing a login: %u soft blocks (limit %u); the account needs time, not retries",
                 lane.softBlockStrikes, policy_.maxSoftBlockStrikes);
        return LoginGateDecision::RefuseSoftBlocked;
    }

    lane.busy = true;
    const bool afterSoftBlock = lane.softBlockStrikes > 0;
    ++lane.attempts;
    LUM_DEBUG(kSubsystem, "login attempt %u granted%s", lane.attempts,
              afterSoftBlock ? " after a soft block" : "");
    return afterSoftBlock ? LoginGateDecision::ProceedAfterSoftBlock
                          : LoginGateDecision::Proceed;
}

LoginGateDecision LoginGate::acquire(std::function<bool()> cancelled) {
    return acquire(std::string(), std::move(cancelled));
}

void LoginGate::report(const std::string& key, game::LoginFailure failure) {
    Lane& lane = laneFor(key);
    std::unique_lock lock(lane.mutex);
    const auto now = clock_();

    switch (failure) {
    case game::LoginFailure::None:
        lane.transientFailures = 0;
        lane.softBlockStrikes = 0;
        lane.notBefore = now;
        break;
    case game::LoginFailure::RateLimited:
        // A soft block both counts as a failure and imposes its own long wait,
        // which is longer than the ordinary backoff. The deadline is pushed past
        // whatever the backoff would have set, never pulled back to it.
        ++lane.softBlockStrikes;
        ++lane.transientFailures;
        lane.notBefore = std::max(lane.notBefore, now + policy_.softBlockBackoff);
        LUM_WARN(kSubsystem,
                 "login soft blocked (strike %u of %u); no login for %lld s",
                 lane.softBlockStrikes, policy_.maxSoftBlockStrikes,
                 static_cast<long long>(policy_.softBlockBackoff.count()));
        break;
    case game::LoginFailure::Exhausted:
    case game::LoginFailure::WrongCredentials:
        // Terminal for the session: the account answered, and the answer will
        // not change by being asked again.
        ++lane.fatalFailures;
        lane.transientFailures = 0;
        lane.softBlockStrikes = 0;
        lane.notBefore = now;
        LUM_WARN(kSubsystem, "login refused fatally (%s); not retrying",
                 failure == game::LoginFailure::Exhausted ? "attempts exhausted"
                                                          : "bad credentials");
        break;
    case game::LoginFailure::Other:
        ++lane.transientFailures;
        lane.notBefore = std::max(lane.notBefore, now + backoffForAttempt(lane.transientFailures));
        break;
    }

    lane.busy = false;
    lane.turn.notify_all();
    lock.unlock();
}

void LoginGate::report(game::LoginFailure failure) {
    report(std::string(), failure);
}

LoginGateStats LoginGate::stats() const {
    LoginGateStats out;
    std::lock_guard lock(lanesMutex_);
    for (const auto& [key, lane] : lanes_) {
        (void)key;
        std::lock_guard laneLock(lane->mutex);
        out.attempts += lane->attempts;
        out.transientFailures += lane->transientFailures;
        out.softBlocks += lane->softBlockStrikes;
        out.fatalFailures += lane->fatalFailures;
        out.totalWaitMs += lane->totalWaitMs;
    }
    return out;
}

void LoginGate::reset() {
    std::lock_guard lock(lanesMutex_);
    for (const auto& [key, lane] : lanes_) {
        (void)key;
        {
            std::lock_guard laneLock(lane->mutex);
            lane->transientFailures = 0;
            lane->softBlockStrikes = 0;
            lane->busy = false;
            lane->notBefore = clock_();
            ++lane->generation;
        }
        lane->turn.notify_all();
    }
}

} // namespace zephyr::bot
