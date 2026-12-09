#include "Core/EventBus.hpp"

#include <algorithm>
#include <chrono>

#include "Core/Logger.hpp"

namespace zephyr::core {

namespace {
constexpr const char* kSubsystem = "core.events";
constexpr size_t kMaxDeferred = 16384;
}

const char* toString(EventType type) noexcept {
    switch (type) {
    case EventType::None: return "none";
    case EventType::ConnectionOpened: return "connection_opened";
    case EventType::ConnectionClosed: return "connection_closed";
    case EventType::PacketReceived: return "packet_received";
    case EventType::PacketSent: return "packet_sent";
    case EventType::SocketError: return "socket_error";
    case EventType::BotCreated: return "bot_created";
    case EventType::BotStateChanged: return "bot_state_changed";
    case EventType::BotConnected: return "bot_connected";
    case EventType::BotDisconnected: return "bot_disconnected";
    case EventType::BotError: return "bot_error";
    case EventType::ClientIdentityConfirmed: return "client_identity_confirmed";
    case EventType::WorldEntered: return "world_entered";
    case EventType::WorldLeft: return "world_left";
    case EventType::WorldUpdated: return "world_updated";
    case EventType::PlayerJoined: return "player_joined";
    case EventType::PlayerLeft: return "player_left";
    case EventType::PlayerUpdated: return "player_updated";
    case EventType::InventoryChanged: return "inventory_changed";
    case EventType::TileChanged: return "tile_changed";
    case EventType::ChatReceived: return "chat_received";
    case EventType::DialogRequest: return "dialog_request";
    case EventType::ScriptStarted: return "script_started";
    case EventType::ScriptStopped: return "script_stopped";
    case EventType::ScriptError: return "script_error";
    case EventType::TaskStateChanged: return "task_state_changed";
    case EventType::ConsoleMessage: return "console_message";
    case EventType::Error: return "error";
    case EventType::StatusChanged: return "status_changed";
    }
    return "unknown";
}

EventBus::EventBus() = default;
EventBus::~EventBus() = default;

EventBus::Subscription EventBus::subscribe(EventType type, Handler handler) {
    Entry entry;
    entry.id = nextId_.fetch_add(1);
    entry.type = type;
    entry.all = false;
    entry.deferred = false;
    entry.handler = std::move(handler);
    const uint64_t id = entry.id;
    {
        std::lock_guard lock(mutex_);
        handlers_.push_back(std::move(entry));
    }
    return Subscription{id, toString(type)};
}

EventBus::Subscription EventBus::subscribeAll(Handler handler) {
    Entry entry;
    entry.id = nextId_.fetch_add(1);
    entry.type = EventType::None;
    entry.all = true;
    entry.deferred = false;
    entry.handler = std::move(handler);
    const uint64_t id = entry.id;
    {
        std::lock_guard lock(mutex_);
        handlers_.push_back(std::move(entry));
    }
    return Subscription{id, "all"};
}

EventBus::Subscription EventBus::subscribeDeferred(EventType type, Handler handler) {
    Entry entry;
    entry.id = nextId_.fetch_add(1);
    entry.type = type;
    entry.all = false;
    entry.deferred = true;
    entry.handler = std::move(handler);
    const uint64_t id = entry.id;
    {
        std::lock_guard lock(mutex_);
        handlers_.push_back(std::move(entry));
    }
    return Subscription{id, std::string("deferred:") + toString(type)};
}

bool EventBus::unsubscribe(uint64_t id) {
    std::lock_guard lock(mutex_);
    const auto it = std::find_if(handlers_.begin(), handlers_.end(),
                                 [id](const Entry& entry) { return entry.id == id; });
    if (it == handlers_.end()) {
        return false;
    }
    handlers_.erase(it);
    return true;
}

void EventBus::publish(EventPtr event) {
    if (!event) {
        return;
    }
    event->sequence = sequence_.fetch_add(1) + 1;
    event->timestampMs = static_cast<uint64_t>(
        std::chrono::duration_cast<std::chrono::milliseconds>(
            std::chrono::steady_clock::now().time_since_epoch())
            .count());
    published_.fetch_add(1);

    std::vector<Entry> snapshot;
    {
        std::lock_guard lock(mutex_);
        snapshot = handlers_;
        // Also queue for the deferred handlers. A deferred subscriber must run on
        // the frame thread (that is the whole point -- it is how Lua stays off a
        // bot's tick thread), and the publishers here are the bot threads, which
        // call publish() and never publishDeferred(). Without this line a
        // deferred subscriber would simply never see a bot event.
        if (deferred_.size() >= kMaxDeferred) {
            deferred_.pop_front();
            dropped_.fetch_add(1);
        }
        deferred_.push_back(event);
    }
    for (auto& entry : snapshot) {
        if (entry.deferred) {
            continue;
        }
        if (entry.all || entry.type == event->type) {
            try {
                entry.handler(*event);
            } catch (const std::exception& error) {
                LUM_ERROR(kSubsystem, "event handler for %s threw: %s", toString(event->type), error.what());
            } catch (...) {
                LUM_ERROR(kSubsystem, "event handler for %s threw an unknown exception", toString(event->type));
            }
        }
    }
}

void EventBus::publishDeferred(EventPtr event) {
    if (!event) {
        return;
    }
    {
        std::lock_guard lock(mutex_);
        if (deferred_.size() >= kMaxDeferred) {
            deferred_.pop_front();
            dropped_.fetch_add(1);
        }
        deferred_.push_back(std::move(event));
    }
}

size_t EventBus::drain(std::chrono::milliseconds budget) {
    std::deque<EventPtr> batch;
    {
        std::lock_guard lock(mutex_);
        batch.swap(deferred_);
    }
    if (batch.empty()) {
        return 0;
    }

    std::vector<Entry> snapshot;
    {
        std::lock_guard lock(mutex_);
        snapshot = handlers_;
    }

    size_t delivered = 0;
    const auto started = std::chrono::steady_clock::now();
    for (const auto& event : batch) {
        if (delivered != 0 && budget != std::chrono::milliseconds::max() &&
            std::chrono::steady_clock::now() - started >= budget) break;
        if (event->sequence == 0) {
            event->sequence = sequence_.fetch_add(1) + 1;
        }
        if (event->timestampMs == 0) {
            event->timestampMs = static_cast<uint64_t>(
                std::chrono::duration_cast<std::chrono::milliseconds>(
                    std::chrono::steady_clock::now().time_since_epoch())
                    .count());
        }
        for (auto& entry : snapshot) {
            if (!entry.deferred) {
                continue;
            }
            if (entry.all || entry.type == event->type) {
                try {
                    entry.handler(*event);
                } catch (const std::exception& error) {
                    LUM_ERROR(kSubsystem, "deferred handler for %s threw: %s", toString(event->type),
                              error.what());
                } catch (...) {
                    LUM_ERROR(kSubsystem, "deferred handler for %s threw an unknown exception",
                              toString(event->type));
                }
            }
        }
        ++delivered;
    }
    if (delivered < batch.size()) {
        std::lock_guard lock(mutex_);
        while (batch.size() > delivered && deferred_.size() < kMaxDeferred) {
            deferred_.push_front(std::move(batch.back()));
            batch.pop_back();
        }
        dropped_.fetch_add(batch.size() - delivered);
    }
    return delivered;
}

size_t EventBus::deferredCount() const {
    std::lock_guard lock(mutex_);
    return deferred_.size();
}

size_t EventBus::subscriberCount() const {
    std::lock_guard lock(mutex_);
    return handlers_.size();
}

void EventBus::clearDeferred() {
    std::lock_guard lock(mutex_);
    deferred_.clear();
}

} // namespace zephyr::core
