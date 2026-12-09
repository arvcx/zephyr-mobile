#pragma once

// Bot subsystem event payloads.
//
// These are the concrete types published on the EventBus by the bot engine and
// consumed by the UI, the Lua dispatcher and the automation manager.

#include <cstdint>
#include <string>
#include <utility>

#include "Bot/BotState.hpp"
#include "Core/EventBus.hpp"

namespace zephyr::bot {

using core::Error;
using core::ErrorCode;
using core::Result;
using core::Status;

struct BotStateChangedEvent : core::Event {
    BotStateChangedEvent(uint32_t id, std::string name, BotState oldState, BotState newState)
        : core::Event(core::EventType::BotStateChanged), botId(id), botName(std::move(name)),
          from(oldState), to(newState) {}

    uint32_t botId = 0;
    std::string botName;
    BotState from = BotState::Created;
    BotState to = BotState::Created;
};

struct BotConnectedEvent : core::Event {
    BotConnectedEvent(uint32_t id, std::string name, std::string serverName, int32_t netId)
        : core::Event(core::EventType::BotConnected), botId(id), botName(std::move(name)),
          server(std::move(serverName)), localNetId(netId) {}

    uint32_t botId = 0;
    std::string botName;
    std::string server;
    int32_t localNetId = 0;
};

struct ClientIdentityConfirmedEvent : core::Event {
    ClientIdentityConfirmedEvent(std::string version, uint32_t wireProtocol, uint32_t doorProtocol)
        : core::Event(core::EventType::ClientIdentityConfirmed), gameVersion(std::move(version)),
          protocol(wireProtocol), redirectProtocol(doorProtocol) {}

    std::string gameVersion;
    uint32_t protocol;
    uint32_t redirectProtocol;
};

struct BotDisconnectedEvent : core::Event {
    BotDisconnectedEvent(uint32_t id, std::string name, DisconnectReason why, std::string text)
        : core::Event(core::EventType::BotDisconnected), botId(id), botName(std::move(name)),
          reason(why), detail(std::move(text)) {}

    uint32_t botId = 0;
    std::string botName;
    DisconnectReason reason = DisconnectReason::None;
    std::string detail;
};

struct BotErrorEvent : core::Event {
    BotErrorEvent(uint32_t id, std::string name, core::Error failure)
        : core::Event(core::EventType::BotError), botId(id), botName(std::move(name)),
          error(std::move(failure)) {}

    uint32_t botId = 0;
    std::string botName;
    core::Error error;
};

struct BotWorldEvent : core::Event {
    BotWorldEvent(core::EventType eventType, uint32_t id, std::string name, int32_t mapWidth,
                  int32_t mapHeight)
        : core::Event(eventType), botId(id), worldName(std::move(name)), width(mapWidth),
          height(mapHeight) {}

    uint32_t botId = 0;
    std::string worldName;
    int32_t width = 0;
    int32_t height = 0;
};

struct BotPlayerEvent : core::Event {
    BotPlayerEvent(core::EventType eventType, uint32_t id, int32_t playerNetId, std::string name,
                   int32_t tileX = 0, int32_t tileY = 0)
        : core::Event(eventType), botId(id), netId(playerNetId), playerName(std::move(name)),
          x(tileX), y(tileY) {}

    uint32_t botId = 0;
    int32_t netId = 0;
    std::string playerName;
    /// Tile coordinates. Filled for a join (where the player spawned) and left
    /// at zero for a leave, which carries no position.
    int32_t x = 0;
    int32_t y = 0;
};

struct BotChatEvent : core::Event {
    BotChatEvent(uint32_t id, std::string who, std::string text)
        : core::Event(core::EventType::ChatReceived), botId(id), name(std::move(who)),
          message(std::move(text)) {}

    uint32_t botId = 0;
    /// The speaker, parsed out of the payload; empty when the server did not
    /// name one (a bare console line is not chat and never reaches here).
    std::string name;
    std::string message;
};

struct BotTileEvent : core::Event {
    BotTileEvent(uint32_t id, int32_t tileX, int32_t tileY, uint16_t newForeground,
                 uint16_t newBackground)
        : core::Event(core::EventType::TileChanged), botId(id), x(tileX), y(tileY),
          foreground(newForeground), background(newBackground) {}

    uint32_t botId = 0;
    int32_t x = 0;
    int32_t y = 0;
    /// The tile after the update. A foreground of 0 means it was emptied.
    uint16_t foreground = 0;
    uint16_t background = 0;
};

/// A server dialog, flattened for the bus.
///
/// The buttons travel as the same `id:label, id:label` string the log prints,
/// because every consumer here (the Lua payload map, the console) carries flat
/// strings; the ids are positional and the labels are what a reply names.
struct BotDialogEvent : core::Event {
    BotDialogEvent(uint32_t id, std::string dialogName, std::string dialogText,
                   std::string dialogButtons)
        : core::Event(core::EventType::DialogRequest), botId(id), name(std::move(dialogName)),
          text(std::move(dialogText)), buttons(std::move(dialogButtons)) {}

    uint32_t botId = 0;
    std::string name;
    std::string text;
    std::string buttons;
};

struct BotActivityEvent : core::Event {
    BotActivityEvent(uint32_t id, ActivityState activity, int32_t posX, int32_t posY,
                     int32_t item)
        : core::Event(core::EventType::StatusChanged), botId(id), state(activity), x(posX), y(posY),
          itemId(item) {}

    uint32_t botId = 0;
    ActivityState state = ActivityState::Idle;
    int32_t x = 0;
    int32_t y = 0;
    int32_t itemId = 0;
};

} // namespace zephyr::bot
