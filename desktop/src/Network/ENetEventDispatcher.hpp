#pragma once

// Lightweight ENet event dispatcher, modelled on GTProxy's event system
// (src/event/event.hpp) without its eventpp dependency.
//
// Four ideas are carried over because they are what makes the dispatcher
// pleasant to use:
//
//   * a priority per listener, so a low level observer (the packet log) runs
//     before or after a policy listener instead of in registration order;
//   * cancellation, so one listener can stop the rest from seeing an event;
//   * a packet-event range keyed by the wire message type, so a subscriber can
//     ask for "ServerHello" rather than filtering every packet;
//   * a RAII ScopedHandle, so a listener is removed even when a caller returns
//     early.
//
// Handles are stable ids, not pointers into a growing vector.

#include <algorithm>
#include <cstdint>
#include <functional>
#include <limits>
#include <map>
#include <utility>
#include <vector>

#include "Protocol/GamePacket.hpp"

namespace zephyr::net {

/// Lower numeric priorities run first. Mirrors GTProxy's event::Priority.
struct Priority {
    static constexpr int8_t Highest = std::numeric_limits<int8_t>::min();
    static constexpr int8_t FairlyHigh = Highest / 2;
    static constexpr int8_t Normal = 0;
    static constexpr int8_t FairlyLow = std::numeric_limits<int8_t>::max() / 2;
    static constexpr int8_t Lowest = std::numeric_limits<int8_t>::max();
};

enum class ENetEventType : uint32_t {
    // Connection lifecycle
    Connecting = 0,
    Connected,
    Disconnecting,
    Disconnected,

    // ENet state
    ConnectionFailed,
    ConnectionTimeout,

    // Packet flow (generic)
    PacketReceived,
    PacketSent,

    // Extended (range coded) payload, channel 1
    ExtendedReceived,

    // Per-message-type events are offset above everything above, so
    // packetEventType(ServerHello) can never collide with a lifecycle value.
    PacketEventOffset = 0x1000,
};

const char* toString(ENetEventType type) noexcept;

/// Maps a wire message type to its own event type, so a listener can subscribe
/// to one packet kind instead of filtering the generic PacketReceived event.
[[nodiscard]] constexpr ENetEventType packetEventType(protocol::NetId id) noexcept {
    return static_cast<ENetEventType>(static_cast<uint32_t>(ENetEventType::PacketEventOffset) +
                                      static_cast<uint32_t>(id));
}

[[nodiscard]] constexpr bool isPacketEvent(ENetEventType type) noexcept {
    return static_cast<uint32_t>(type) >=
           static_cast<uint32_t>(ENetEventType::PacketEventOffset);
}

struct ENetEvent {
    ENetEventType type;
    mutable bool canceled = false;

    explicit ENetEvent(ENetEventType t) : type(t) {}
    virtual ~ENetEvent() = default;

    /// Stops the remaining listeners for this event from running.
    void cancel() const { canceled = true; }
};

struct ENetConnectionEvent : ENetEvent {
    std::string peer;
    std::string detail;

    ENetConnectionEvent(ENetEventType t, std::string p, std::string d = {})
        : ENetEvent(t), peer(std::move(p)), detail(std::move(d)) {}
};

struct ENetPacketEvent : ENetEvent {
    protocol::GamePacket packet;

    ENetPacketEvent(ENetEventType t, protocol::GamePacket pkt)
        : ENetEvent(t), packet(std::move(pkt)) {}
};

struct ENetExtendedEvent : ENetEvent {
    std::vector<uint8_t> data;

    explicit ENetExtendedEvent(std::vector<uint8_t> d)
        : ENetEvent(ENetEventType::ExtendedReceived), data(std::move(d)) {}
};

class ENetEventDispatcher {
public:
    using Callback = std::function<void(const ENetEvent&)>;
    using Handle = uint64_t;
    static constexpr Handle kInvalidHandle = 0;

    ENetEventDispatcher() = default;
    ~ENetEventDispatcher() = default;

    ENetEventDispatcher(const ENetEventDispatcher&) = delete;
    ENetEventDispatcher& operator=(const ENetEventDispatcher&) = delete;

    /// Registers `callback` for `type`, ordered by `priority`. Returns a stable
    /// id; registering a later listener never invalidates an earlier id.
    Handle on(ENetEventType type, Callback callback, int8_t priority = Priority::Normal) {
        if (!callback) {
            return kInvalidHandle;
        }
        const Handle id = ++nextId_;
        auto& entries = handlers_[type];
        const Entry entry{priority, id, std::move(callback)};

        auto pos = std::find_if(entries.begin(), entries.end(),
                                [priority](const Entry& e) { return e.priority > priority; });
        entries.insert(pos, std::move(entry));
        return id;
    }

    /// Removes the listener registered under `handle` for `type`.
    bool off(ENetEventType type, Handle handle) {
        if (handle == kInvalidHandle) {
            return false;
        }
        auto it = handlers_.find(type);
        if (it == handlers_.end()) {
            return false;
        }
        auto& entries = it->second;
        const auto removed = std::erase_if(
            entries, [handle](const Entry& e) { return e.handle == handle; });
        return removed != 0;
    }

    /// Runs every listener for the event's type in priority order, stopping if
    /// a listener cancels it. The list is copied first so a listener may
    /// register or remove during dispatch.
    void dispatch(const ENetEvent& event) {
        auto it = handlers_.find(event.type);
        if (it == handlers_.end()) {
            return;
        }
        const auto snapshot = it->second;
        for (const auto& entry : snapshot) {
            if (event.canceled) {
                break;
            }
            if (entry.callback) {
                entry.callback(event);
            }
        }
    }

    [[nodiscard]] size_t count(ENetEventType type) const {
        auto it = handlers_.find(type);
        return it == handlers_.end() ? 0 : it->second.size();
    }

    void clear() { handlers_.clear(); }

private:
    struct Entry {
        int8_t priority;
        Handle handle;
        Callback callback;
    };

    std::map<ENetEventType, std::vector<Entry>> handlers_;
    Handle nextId_ = 0;
};

/// Owns a listener registration and removes it on destruction. Mirrors
/// GTProxy's ScopedHandle; the dispatcher must outlive the handle.
class ScopedENetListener {
public:
    ScopedENetListener() = default;

    ScopedENetListener(ENetEventDispatcher& dispatcher, ENetEventType type,
                       ENetEventDispatcher::Callback callback,
                       int8_t priority = Priority::Normal)
        : dispatcher_(&dispatcher), type_(type) {
        handle_ = dispatcher_->on(type_, std::move(callback), priority);
    }

    ~ScopedENetListener() { reset(); }

    ScopedENetListener(ScopedENetListener&& other) noexcept
        : dispatcher_(other.dispatcher_), type_(other.type_), handle_(other.handle_) {
        other.dispatcher_ = nullptr;
        other.handle_ = ENetEventDispatcher::kInvalidHandle;
    }

    ScopedENetListener& operator=(ScopedENetListener&& other) noexcept {
        if (this != &other) {
            reset();
            dispatcher_ = other.dispatcher_;
            type_ = other.type_;
            handle_ = other.handle_;
            other.dispatcher_ = nullptr;
            other.handle_ = ENetEventDispatcher::kInvalidHandle;
        }
        return *this;
    }

    ScopedENetListener(const ScopedENetListener&) = delete;
    ScopedENetListener& operator=(const ScopedENetListener&) = delete;

    void reset() {
        if (dispatcher_ == nullptr) {
            return;
        }
        dispatcher_->off(type_, handle_);
        dispatcher_ = nullptr;
        handle_ = ENetEventDispatcher::kInvalidHandle;
    }

    [[nodiscard]] bool active() const { return dispatcher_ != nullptr; }

private:
    ENetEventDispatcher* dispatcher_ = nullptr;
    ENetEventType type_ = ENetEventType::Connecting;
    ENetEventDispatcher::Handle handle_ = ENetEventDispatcher::kInvalidHandle;
};

} // namespace zephyr::net
