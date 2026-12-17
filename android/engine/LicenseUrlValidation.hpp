#pragma once
#include <string_view>
namespace zephyr::android {
inline bool validLicenseUrlText(std::string_view url) {
    // Same as desktop: http or https, no userinfo/query/fragment/whitespace.
    // The desktop client ships http://13.55.183.221 as its default; the mobile
    // client must accept the same scheme or the default is rejected on entry.
    if (!url.starts_with("http://") && !url.starts_with("https://")) return false;
    return url.find_first_of("@?#\\ \t\r\n") == std::string_view::npos;
}
}
