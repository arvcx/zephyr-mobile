#include "Bot/Bot.hpp"

int main(int argc, char**) {
    zephyr::bot::BotConfig config;
    config.name = "probe";
    zephyr::bot::Bot bot(1, std::move(config), nullptr, nullptr);
    if (argc > 1000) {
        static_cast<void>(bot.start());
        bot.tick(1);
    }
    return 0;
}
