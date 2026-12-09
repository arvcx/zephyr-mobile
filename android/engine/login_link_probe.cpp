#include "Bot/BotConnection.hpp"
int main(int argc, char**) {
    zephyr::bot::BotConnection connection(nullptr, 1);
    if (argc > 1000) return connection.connect(zephyr::bot::BotCredentials{}).isOk() ? 0 : 1;
    return 0;
}
