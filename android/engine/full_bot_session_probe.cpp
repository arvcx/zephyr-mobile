#include "FullBotSession.hpp"

int main(int argc, char**) {
    if (argc > 1000) {
        zephyr::core::SecureStorage storage("probe");
        zephyr::bot::BotConfig config;
        config.name = "probe";
        zephyr::android::FullBotSession session(1, std::move(config), storage, [] { return false; });
        static_cast<void>(session.start());
        static_cast<void>(session.state());
        static_cast<void>(session.botState());
        static_cast<void>(session.authenticatedLtoken());
        session.stop();
    }
    return 0;
}
