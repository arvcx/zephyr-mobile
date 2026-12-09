#include "Protocol/PacketTypes.hpp"

namespace zephyr::protocol {

std::string netIdName(NetId id) {
    switch (id) {
    case netid::ServerHello: return "SERVER_HELLO";
    case netid::Text: return "TEXT";
    case netid::GameMessage: return "GAME_MESSAGE";
    case netid::GameUpdatePacket: return "GAME_UPDATE_PACKET";
    case netid::Track: return "TRACK";
    case netid::ClientLogRequest: return "CLIENT_LOG_REQUEST";
    default: break;
    }
    return "MSG_" + std::to_string(id);
}

} // namespace zephyr::protocol
