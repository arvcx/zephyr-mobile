#include "UI/UIAnim.hpp"

#include <algorithm>
#include <cmath>
#include <unordered_map>

namespace zephyr::ui::anim {

namespace {

/// A frame longer than this is a stall (a blocking read, a dragged window on
/// some compositors, a debugger break), not a slow frame. Clamping is what
/// stops a tween from jumping the width of the window after one.
constexpr float kMaxDelta = 1.0f / 15.0f;

/// Below this the tween is considered arrived. Without it the exponential tail
/// keeps nudging a value by less than a thousandth for ever, and a layout that
/// derives a pixel from it jitters in the last digit.
constexpr float kSettled = 0.001f;

/// How often the store sweeps, and how long a key survives without being asked
/// for. A key that has not been drawn for this long belongs to a widget that is
/// gone — a retired toast, a row that scrolled out of a list — so dropping it
/// keeps the store bounded over a session measured in days rather than frames.
constexpr float kSweepInterval = 5.0f;
constexpr float kEvictAfter = 30.0f;

float g_delta = 1.0f / 60.0f;
float g_clock = 0.0f;
float g_lastSweep = 0.0f;
bool g_enabled = true;

struct Entry {
    float value = 0.0f;
    float lastUsed = 0.0f;
};

std::unordered_map<std::string, Entry>& store() {
    static std::unordered_map<std::string, Entry> values;
    return values;
}

/// FNV-1a, the same hash the rttex decoder uses. Only needs to spread short
/// keys across the bucket count; it is not used for anything that must match
/// across processes.
size_t hashKey(const std::string& key) {
    size_t hash = 2166136261u;
    for (const char c : key) {
        hash ^= static_cast<size_t>(static_cast<unsigned char>(c));
        hash *= 16777619u;
    }
    return hash;
}

} // namespace

void beginFrame(float deltaSeconds) {
    g_delta = std::clamp(deltaSeconds, 0.0f, kMaxDelta);
    g_clock += g_delta;
    if (g_clock - g_lastSweep < kSweepInterval) {
        return;
    }
    g_lastSweep = g_clock;
    std::unordered_map<std::string, Entry>& values = store();
    for (auto it = values.begin(); it != values.end();) {
        if (g_clock - it->second.lastUsed > kEvictAfter) {
            it = values.erase(it);
        } else {
            ++it;
        }
    }
}

float delta() { return g_delta; }

float clock() { return g_clock; }

void setEnabled(bool value) { g_enabled = value; }


float approach(float current, float target, float speed) {
    if (!g_enabled || speed <= 0.0f || g_delta <= 0.0f) {
        return target;
    }
    // 1 - e^(-speed*dt) is the fraction of the remaining distance to cover this
    // frame. It is exact for any dt, which is the point: a 30fps and a 144fps
    // machine converge at the same wall clock rate.
    const float covered = 1.0f - std::exp(-speed * g_delta);
    return current + (target - current) * covered;
}

float ease(float t) {
    const float clamped = std::clamp(t, 0.0f, 1.0f);
    const float inverse = 1.0f - clamped;
    return 1.0f - inverse * inverse * inverse;
}

float value(const std::string& key, float target, float speed) {
    if (!g_enabled) {
        return target;
    }
    std::unordered_map<std::string, Entry>& values = store();
    const auto it = values.find(key);
    if (it == values.end()) {
        values.emplace(key, Entry{target, g_clock});
        return target;
    }
    it->second.lastUsed = g_clock;
    if (std::fabs(target - it->second.value) < kSettled) {
        it->second.value = target;
        return target;
    }
    it->second.value = approach(it->second.value, target, speed);
    return it->second.value;
}


float pulse(const std::string& key, float periodSeconds, float low, float high) {
    if (!g_enabled || periodSeconds <= 0.0f) {
        return high;
    }
    const float wrapped = std::fmod(g_clock, periodSeconds);
    // A full period of phase offset per key, so a row of live dots ripples
    // instead of blinking as one.
    const float phase = static_cast<float>(hashKey(key) % 1024u) / 1024.0f;
    const float t = std::fmod(wrapped / periodSeconds + phase, 1.0f);
    // Raised cosine: smooth at both ends, so the dot breathes instead of
    // bouncing off a hard edge.
    const float wave = 0.5f - 0.5f * std::cos(t * 6.2831853f);
    return low + (high - low) * wave;
}

} // namespace zephyr::ui::anim
