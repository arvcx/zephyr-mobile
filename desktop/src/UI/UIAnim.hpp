#pragma once

// Motion primitives for the UI.
//
// ImGui has no animation system of its own: a hovered button is instantly a
// different colour and a selected tab is instantly a different button. This
// module is the small amount of machinery needed to make those changes *travel*
// instead of snapping, which is what separates an application that feels
// considered from one that feels like a form.
//
// The whole thing is three ideas:
//
//   * a clamped frame delta, because a tween driven by a stalled frame jumps,
//   * exponential approach (frame rate independent, no easing table), and
//   * a keyed store of values still moving towards a target, so a widget that
//     was off screen for a frame resumes its motion rather than restarting it.
//
// Everything is driven from real state. A value is only ever tweened *towards
// what the widget would show instantly*, so no screen ever displays a number
// that is not the number: an animated ping readout converges on the measured
// value, and the measurement is what stays on screen.
//
// Keys are short strings naming one animated thing ("nav.pill", "toast.0").
// They are never derived from data or from a pointer, so the store cannot grow
// without bound. Everything here runs on the UI thread, like every other UI
// call: a worker publishes an event and the frame loop reads it.

#include <string>

namespace zephyr::ui::anim {

/// Advances the clock by one frame. `deltaSeconds` is clamped internally, so a
/// debugger break or a blocked frame cannot fling a tween across the screen.
/// Call once per frame, before anything asks for a delta.
void beginFrame(float deltaSeconds);

/// The clamped frame delta in seconds.
float delta();

/// Seconds since the first frame. Monotonic, and the phase source for pulses.
float clock();

/// Turns animation off. With it off every tween reports its target on the same
/// frame, so the interface behaves identically with nothing moving. Backs the
/// appearance.animate setting, which is the reduced-motion escape hatch.
void setEnabled(bool enabled);
///
/// `speed` is in e-folds per second: 14 covers about 95% of a step in 210ms
/// whatever the frame rate, which is why this is not a fixed per-frame lerp.
float approach(float current, float target, float speed);

/// Ease-out cubic on 0..1. For one-shot transitions, where the motion has to
/// decelerate into its final position instead of arriving at constant speed.
float ease(float t);

/// Keyed animated value: returns the current position, having moved it one
/// frame towards `target`.
///
/// The first call for a key snaps. There is nothing to animate from, and a
/// widget appearing for the first time should not fade up from zero. A target
/// within a thousandth of the current position is snapped exactly, so a settled
/// tween stops instead of creeping in the last decimal forever.
///
/// A key survives thirty seconds without being asked for and is then dropped,
/// which is what keeps the store bounded: keys belonging to things that are
/// genuinely gone (a retired toast, a recycled list row) cost nothing to
/// forget. Keys that name a thing which comes *back* should therefore be stable
/// across its lifetime — a per item serial, not a loop index.
float value(const std::string& key, float target, float speed = 14.0f);

/// Drops a key's stored value, so the next value() call for it snaps again.
/// For a widget whose identity changed under it, e.g. a recycled list row.
/// comes from the key's hash, so two live dots are never in step and a single
/// dot never restarts because the frame rate changed.
float pulse(const std::string& key, float periodSeconds, float low = 0.0f, float high = 1.0f);

} // namespace zephyr::ui::anim
