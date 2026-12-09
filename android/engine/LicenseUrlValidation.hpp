#pragma once
#include <string_view>
namespace zephyr::android {
inline bool validLicenseUrlText(std::string_view url) {
    return url.starts_with("https://") && url.find_first_of("@?#\\ \t\r\n") == std::string_view::npos;
}
}
