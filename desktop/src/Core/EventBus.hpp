#pragma once

// Typed event bus.
//
// Producers are network threads, bots, the Lua dispatcher and the automation
// engine. Consumers are the UI (main thread) and optional engine listeners.
//
// Two delivery modes exist:
//   * Immediate  - handler runs on the publishing thread (engine listeners).
//   * Deferred   - record is queued and delivered by drain() on the main
//                  thread (UI listeners), which keeps widgets thread safe.

#include <atomic>
#include <chrono>
#include <cstdint>
#include <deque>
#include <functional>
#include <memory>
#include <mutex>
#include <string>
#include <string_view>
#include <unordered_map>
#include <vector>

#include "Core/Error.hpp"

namespace zephyr::core {

enum class EventType : uint16_t {
    None = 0,

    // Connection / network
    ConnectionOpened = 1,
    ConnectionClosed = 2,
    PacketReceived = 3,
    PacketSent = 4,
    SocketError = 5,

    // Bot
    BotCreated = 10,
    BotStateChanged = 11,
    BotConnected = 12,
    BotDisconnected = 13,
    BotError = 14,
    ClientIdentityConfirmed = 15,

    // World / player
    WorldEntered = 20,
    WorldLeft = 21,
    WorldUpdated = 22,
    PlayerJoined = 23,
    PlayerLeft = 24,
    PlayerUpdated = 25,
    InventoryChanged = 26,
    TileChanged = 27,
    ChatReceived = 28,
    /// A server dialog arrived (OnDialogRequest); see Bot::dialogReturn.
    DialogRequest = 29,

    // Scripting
    ScriptStarted = 40,
    ScriptStopped = 41,
    ScriptError = 42,

    // Automation
    TaskStateChanged = 50,

    // Console / diagnostics
    ConsoleMessage = 60,
    Error = 61,
    StatusChanged = 62,
};

const char* toString(EventType type) noexcept;

/// Base class for every event payload. `sequence` is a monotonically increasing
/// id assigned by the bus, which lets consumers detect gaps after a burst.
struct Event {
    explicit Event(EventType eventType) : type(eventType) {}
    virtual ~Event() = default;

    EventType type;
    uint64_t sequence = 0;
    uint64_t timestampMs = 0;
    std::string source;   ///< subsystem that produced the event
};

using EventPtr = std::shared_ptr<Event>;

struct ConnectionEvent : Event {
    explicit ConnectionEvent(EventType eventType, uint64_t id, std::string peerAddress)
        : Event(eventType), connectionId(id), peer(std::move(peerAddress)) {}
    uint64_t connectionId = 0;
    std::string peer;
    std::string detail;
    bool isHttp = false;
    bool isEncrypted = false;
};

struct PacketEvent : Event {
    explicit PacketEvent(EventType eventType, uint64_t id, std::string packetDirection)
        : Event(eventType), connectionId(id), direction(std::move(packetDirection)) {}
    uint64_t connectionId = 0;
    std::string direction;
    uint16_t netId = 0;
    std::string typeName;
    size_t size = 0;
    std::string summary;
};

struct BotEvent : Event {
    explicit BotEvent(EventType eventType, uint32_t id, std::string name)
        : Event(eventType), botId(id), botName(std::move(name)) {}
    uint32_t botId = 0;
    std::string botName;
    std::string from;
    std::string to;
    std::string detail;
};

struct WorldEvent : Event {
    explicit WorldEvent(EventType eventType, uint32_t id) : Event(eventType), botId(id) {}
    uint32_t botId = 0;
    std::string worldName;
    int32_t width = 0;
    int32_t height = 0;
};

struct PlayerEvent : Event {
    explicit PlayerEvent(EventType eventType, uint32_t id, int32_t netId)
        : Event(eventType), botId(id), playerId(netId) {}
    uint32_t botId = 0;
    int32_t playerId = 0;
    std::string playerName;
};

struct ScriptEvent : Event {
    explicit ScriptEvent(EventType eventType, std::string name)
        : Event(eventType), scriptName(std::move(name)) {}
    std::string scriptName;
    std::string detail;
};

struct ConsoleEvent : Event {
    explicit ConsoleEvent(std::string level, std::string text)
        : Event(EventType::ConsoleMessage), severity(std::move(level)), message(std::move(text)) {}
    std::string severity;
    std::string message;
};

struct ErrorEvent : Event {
    explicit ErrorEvent(Error errorValue, std::string origin)
        : Event(EventType::Error), error(std::move(errorValue)), source(std::move(origin)) {}
    Error error;
    std::string source;
};

struct TaskEvent : Event {
    explicit TaskEvent(uint32_t id, std::string name, std::string taskState)
        : Event(EventType::TaskStateChanged), botId(id), taskName(std::move(name)),
          state(std::move(taskState)) {}
    uint32_t botId = 0;
    std::string taskName;
    std::string state;
};

struct StatusEvent : Event {
    explicit StatusEvent(std::string name, std::string text)
        : Event(EventType::StatusChanged), key(std::move(name)), value(std::move(text)) {}
    std::string key;
    std::string value;
};

class EventBus {
public:
    using Handler = std::function<void(const Event&)>;

    struct Subscription {
        uint64_t id = 0;
        std::string name;
    };

    EventBus();
    ~EventBus();

    EventBus(const EventBus&) = delete;
    EventBus& operator=(const EventBus&) = delete;

    /// Subscribes to every event of a type. `name` only exists for debugging
    /// and for removeSubscription().
    Subscription subscribe(EventType type, Handler handler);
    Subscription subscribeAll(Handler handler);

    /// Subscribes with main thread delivery. Handlers run inside drain().
    Subscription subscribeDeferred(EventType type, Handler handler);

    bool unsubscribe(uint64_t id);

    /// Publishes to immediate subscribers on the calling thread.
    void publish(EventPtr event);

    /// Publishes to deferred subscribers; the record is delivered by drain().
    void publishDeferred(EventPtr event);

    /// Delivers every queued event on the calling thread. UI calls this once
    /// per frame from main().
    size_t drain(std::chrono::milliseconds budget = std::chrono::milliseconds::max());

    [[nodiscard]] size_t deferredCount() const;
    [[nodiscard]] uint64_t publishedCount() const noexcept { return published_.load(); }
    [[nodiscard]] size_t subscriberCount() const;

    /// Drops queued events without delivering them (used on shutdown).
    void clearDeferred();

private:
    struct Entry {
        uint64_t id = 0;
        EventType type = EventType::None;
        bool all = false;
        bool deferred = false;
        Handler handler;
    };

    mutable std::mutex mutex_;
    std::vector<Entry> handlers_;
    std::deque<EventPtr> deferred_;
    std::atomic<uint64_t> nextId_{1};
    std::atomic<uint64_t> sequence_{0};
    std::atomic<uint64_t> published_{0};
    std::atomic<size_t> dropped_{0};
};

} // namespace zephyr::core
