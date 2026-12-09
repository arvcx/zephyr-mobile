#pragma once
#include <string>
#include <string_view>

namespace zephyr::android {
// Recover a renewed bare token with the identity that was sent with it.
inline std::string packRenewedToken(std::string_view token, std::string_view original,
                                    std::string_view rid, std::string_view mac, std::string_view wk) {
    if (token.empty()) return {};
    if (token.find('|') != std::string_view::npos) return std::string(token);
    const auto split = original.find('|');
    std::string result(token);
    if (split != std::string_view::npos) result.append(original.substr(split));
    else { result.append("|").append(rid).append("|").append(mac).append("|").append(wk); }
    return result;
}
}
