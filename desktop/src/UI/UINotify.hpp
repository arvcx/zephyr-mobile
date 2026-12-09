#pragma once

// Transient notifications, bottom right.
//
// A command run from a button, or a key binding, has nowhere to put its result:
// the cursor happens to be wherever the button was, so the answer used to land
// in the middle of an unrelated table. A toast is the fix, and it is also the
// one place in the interface where a message can be *transient*: it appears,
// holds long enough to read, and leaves on its own without anyone having to
// dismiss it.
//
// Nothing is invented. A toast only ever carries text a real subsystem
// produced, with the same StatusKind the inline path would have used, so the
// colour still means what it means everywhere else.

#include <string>

#include "UI/UIWidgets.hpp"

namespace zephyr::ui {

/// Queues a message. Safe to call every frame; the queue is capped, so a
/// runaway caller cannot grow it. Anything beyond the cap retires the oldest.
void notify(const std::string& text, StatusKind kind = StatusKind::Neutral);

/// Draws the visible toasts. Called once per frame by the UI manager, after
/// the page has drawn, so a toast is never clipped by a page's child window.
void drawNotifications();

/// Drops every queued message. Used when the window is shutting down.
} // namespace zephyr::ui
