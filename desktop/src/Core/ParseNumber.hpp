#pragma once
#include <charconv>
#include <string_view>

#if defined(__ANDROID__)
#include <cerrno>
#include <cctype>
#include <cmath>
#include <cstdlib>
#include <locale.h>
#include <string>
#endif

namespace zephyr::core {
inline std::from_chars_result parseDouble(const char* first, const char* last, double& result) {
#if defined(__ANDROID__)
    // NDK libc++ lacks floating-point from_chars; keep numeric parsing in the C locale.
    struct Locale {
        locale_t value = newlocale(LC_NUMERIC_MASK, "C", nullptr);
        ~Locale() { if (value != nullptr) freelocale(value); }
    };
    static const Locale locale;
    if (!locale.value || first == last || *first == '+' ||
        !(std::isdigit(static_cast<unsigned char>(*first)) || *first == '-' || *first == '.'))
        return {first, std::errc::invalid_argument};
    std::string text(first, last);
    const size_t zero = text[0] == '-' ? 1 : 0;
    if (text.size() > zero + 1 && text[zero] == '0' && (text[zero + 1] == 'x' || text[zero + 1] == 'X'))
        text.resize(zero + 1);
    char* end = nullptr;
    errno = 0;
    const double parsed = strtod_l(text.c_str(), &end, locale.value);
    const auto offset = end - text.c_str();
    if (offset == 0) return {first, std::errc::invalid_argument};
    if (errno == ERANGE && (parsed == 0 || !std::isfinite(parsed))) return {first + offset, std::errc::result_out_of_range};
    result = parsed;
    return {first + offset, {}};
#else
    return std::from_chars(first, last, result);
#endif
}
} // namespace zephyr::core
