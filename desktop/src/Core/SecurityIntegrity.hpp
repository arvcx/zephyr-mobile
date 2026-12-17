#pragma once

// Baseline tamper and debug signals (PRD Zephyr Beta Security §5.1).
//
// Deliberately modest and honest: these RAISE THE COST of a casual patch and
// give a second, independent place that must agree the app is licensed, but a
// skilled attacker defeats any single check. This is defense-in-depth, not a
// guarantee. Nothing here is advertised as unbreakable.
//
// Three signals, all cheap and all evaluated once at startup:
//   1. A debugger present under this process (Windows IsDebuggerPresent /
//      CheckRemoteDebuggerPresent). In a Release build, a debugger attached to
//      the license path is treated as hostile. Debug builds ignore this, since
//      a developer runs under one on purpose.
//   2. The module's own on-disk bytes still match a hash taken at startup, so a
//      trivial runtime patch that rewrites .text is noticed by a later re-read.
//   3. A self CRC over the security code section is checked against the same
//      value computed at load.
//
// The result feeds `SecurityIntegrity::tampered()`, which the license gate AND
// the functional layer (bot creation) both consult, so flipping the UI flag
// alone does not unlock the app.

#include <cstdint>
#include <string>

namespace zephyr::core {

class SecurityIntegrity {
public:
    /// Evaluates the signals once. Safe to call again (re-reads the on-disk
    /// module and re-checks the debugger). Cheap enough for startup.
    static void evaluate();

    /// True when any signal fired. A tampered process is unlicensed by policy.
    [[nodiscard]] static bool tampered() noexcept;

    /// A short, non-sensitive reason for the log ("debugger", "module-changed",
    /// or empty). Never contains addresses or hashes.
    [[nodiscard]] static const std::string& reason();

    /// Re-checks the cheap signals (debugger present, module bytes unchanged).
    /// Call it from the frame loop on a coarse cadence: a one-shot startup check
    /// is defeated by attaching a debugger afterwards, so the check has to run
    /// again while the app is live. Bounded cost: it re-reads the module, which
    /// for this binary is a few milliseconds; do not call it every frame.
    static void recheck();

    /// Development override, read once: ZEPHYR_DEV_BYPASS_GATE also disables
    /// the tamper check in non-NDEBUG builds, so a smoke run on an unsigned dev
    /// machine is not blocked. Compiled out of Release.
    static void setDevelopmentRelaxed(bool relaxed);
};

} // namespace zephyr::core
