#pragma once

// A GrowID-shaped name for a Google account that has no Growtopia account yet.
//
// Growtopia's web sign-in stops at a "choose your name" form for an account with
// no GrowID behind it, and that form is the only thing standing between a
// finished Google sign-in and an ltoken. Leaving it to the user means the pane
// sits there after a successful Google sign-in with an empty field, so one is
// filled in when the form has not been given a name already.
//
// Generated names have seven uppercase alphanumeric characters and start with
// a letter, for example "XHAN8GS".

#include <random>
#include <string>

namespace zephyr::ui {

/// The name for one attempt, drawn from `rng`.
///
/// Separate from the no-argument form so the output can be pinned by a test with
/// a fixed engine: a generator that can only be exercised through
/// std::random_device has nothing a suite can assert.
[[nodiscard]] std::string generateGrowId(std::mt19937& rng);

/// The same, seeded from the system entropy source. One call per sign-in.
[[nodiscard]] std::string generateGrowId();

} // namespace zephyr::ui
