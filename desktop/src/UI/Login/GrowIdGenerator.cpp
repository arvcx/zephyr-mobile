#include "UI/Login/GrowIdGenerator.hpp"

#include <cstddef>
#include <string_view>

namespace zephyr::ui {

namespace {

constexpr std::string_view kCharacters = "ABCDEFGHIJKLMNOPQRSTUVWXYZ0123456789";
constexpr std::size_t kLetterCount = 26;
constexpr std::size_t kNameLength = 7;

} // namespace

std::string generateGrowId(std::mt19937& rng) {
    std::uniform_int_distribution<std::size_t> pickLetter(0, kLetterCount - 1);
    std::uniform_int_distribution<std::size_t> pickCharacter(0, kCharacters.size() - 1);
    std::string name(kNameLength, '\0');
    name.front() = kCharacters[pickLetter(rng)];
    for (std::size_t i = 1; i < name.size(); ++i) {
        name[i] = kCharacters[pickCharacter(rng)];
    }
    return name;
}

std::string generateGrowId() {
    std::mt19937 rng(std::random_device{}());
    return generateGrowId(rng);
}

} // namespace zephyr::ui
