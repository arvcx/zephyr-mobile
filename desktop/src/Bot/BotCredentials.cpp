#include "Bot/BotCredentials.hpp"

namespace zephyr::bot {

std::string Session::describe() const {
    std::string text = username;
    text += " (";
    text += serverHost;
    text += ':';
    text += std::to_string(serverPort);
    text += ')';
    return text;
}

} // namespace zephyr::bot
