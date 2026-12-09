#pragma once

// Panel settings that live in the configuration file.
//
// A panel keeps a setting in a member for the frame it draws, but the file is
// what survives a restart. A toggle that is only written into a member comes
// back at its default on the next start, which is the same as a setting that
// does not work: the user flips it, the app agrees, and nothing remembers it.
//
// The two helpers here are the whole pattern: read the value once, write it
// back when it changes, and never show a value the file does not hold.

#include <string>

namespace zephyr::core {
struct AppContext;
} // namespace zephyr::core

namespace zephyr::ui {

/// Reads a setting from the configuration file.
///
/// The fallback is what the caller uses when the file does not hold the key
/// yet: a panel's own default, so a fresh install keeps the behaviour the
/// panel was written for.
[[nodiscard]] bool configBool(const core::AppContext& app, const std::string& key, bool fallback);

/// Writes a setting back to the configuration file and saves it.
///
/// A file that cannot be written reverts the value and reports the failure, so
/// a panel never shows a setting the configuration does not hold. Returns true
/// when the value reached the file.
bool persistBool(core::AppContext& app, const std::string& key, bool value);

} // namespace zephyr::ui
