#pragma once

#include <chrono>
#include <filesystem>
#include <string>

namespace zephyr::ui {

class TemporaryBrowserProfile {
public:
    TemporaryBrowserProfile() {
        namespace fs = std::filesystem;
        std::error_code error;
        const auto root = fs::temp_directory_path(error);
        if (error) return;
        const auto stamp = std::chrono::system_clock::now().time_since_epoch().count();
        for (unsigned attempt = 0; attempt < 32; ++attempt) {
            const auto candidate = root / ("zephyr_signin_" + std::to_string(stamp) +
                                           "_" + std::to_string(attempt));
            if (fs::create_directory(candidate, error)) {
                path_ = candidate;
                return;
            }
            if (error && error != std::errc::file_exists) return;
        }
    }

    TemporaryBrowserProfile(const TemporaryBrowserProfile&) = delete;
    TemporaryBrowserProfile& operator=(const TemporaryBrowserProfile&) = delete;

    ~TemporaryBrowserProfile() {
        if (path_.empty()) return;
        std::error_code ignored;
        std::filesystem::remove_all(path_, ignored);
    }

    [[nodiscard]] const std::filesystem::path& path() const noexcept { return path_; }

private:
    std::filesystem::path path_;
};

} // namespace zephyr::ui
