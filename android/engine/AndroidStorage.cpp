#include "Core/Storage.hpp"

#include <algorithm>
#include <cerrno>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <mutex>
#include <sstream>
#include <system_error>
#include <vector>
#include <fcntl.h>
#include <unistd.h>

namespace zephyr::core {
namespace fs = std::filesystem;
namespace {
std::mutex rootMutex;
std::string defaultRootPath;

Error failure(const char* message, const fs::path& path, const std::string& reason = {}) {
    Error error = Error(ErrorCode::STORAGE_UNAVAILABLE, message).with("path", path.string());
    if (!reason.empty()) error = error.with("reason", reason);
    return error;
}

fs::path absoluteInput(const fs::path& root, const fs::path& candidate) {
    return candidate.is_absolute() ? candidate : root / candidate;
}

bool within(const fs::path& root, const fs::path& candidate) {
    if (root.empty() || !root.is_absolute() || candidate.empty()) return false;
    std::error_code ec;
    const fs::path base = fs::weakly_canonical(root, ec);
    if (ec) return false;
    const fs::path resolved = fs::weakly_canonical(candidate.is_absolute() ? candidate : root / candidate, ec);
    if (ec) return false;
    auto b = base.begin();
    auto t = resolved.begin();
    for (; b != base.end(); ++b, ++t) {
        if (t == resolved.end() || *b != *t) return false;
    }
    return true;
}
} // namespace

Storage::Storage(std::string root) : root_(std::move(root)) {
    while (root_.size() > 1 && root_.back() == '/') root_.pop_back();
}
void Storage::setDefaultRoot(std::string root) {
    std::lock_guard lock(rootMutex);
    defaultRootPath = fs::path(root).is_absolute() ? std::move(root) : std::string{};
}
std::string Storage::defaultRoot() {
    std::lock_guard lock(rootMutex);
    return defaultRootPath;
}
std::string Storage::executableDirectory() { return {}; }
Storage::LegacyProfileMigration Storage::migrateLegacyProfile() { return {}; }

std::string Storage::path(std::string_view relative) const {
    if (relative.empty() || fs::path(relative).is_absolute() || !within(root_, fs::path(relative))) return {};
    return (fs::path(root_) / fs::path(relative)).lexically_normal().string();
}
bool Storage::isInsideRoot(std::string_view candidate) const { return within(root_, fs::path(candidate)); }
std::string Storage::configDir() const { return path("config"); }
std::string Storage::botsDir() const { return path("bots"); }
std::string Storage::scriptsDir() const { return path("scripts"); }
std::string Storage::logsDir() const { return path("logs"); }
std::string Storage::cacheDir() const { return path("cache"); }
std::string Storage::dataDir() const { return path("data"); }

Status Storage::ensureDirectory(const std::string& dir) const {
    if (!isInsideRoot(dir)) return failure("directory is outside the storage root", dir);
    const fs::path resolved = absoluteInput(root_, dir);
    std::error_code ec;
    fs::create_directories(resolved, ec);
    if (ec) return failure("cannot create directory", resolved, ec.message());
    if (!fs::is_directory(resolved, ec) || ec) return failure("path is not a directory", resolved, ec.message());
    return Status::ok();
}
Status Storage::ensureLayout() const {
    for (const std::string& dir : {configDir(), botsDir(), scriptsDir(), logsDir(), cacheDir(), dataDir()}) {
        const Status status = ensureDirectory(dir);
        if (!status.isOk()) return status;
    }
    return Status::ok();
}
Status Storage::readFile(const std::string& file, std::string& out) const {
    if (!isInsideRoot(file)) return failure("file is outside the storage root", file);
    std::ifstream stream(absoluteInput(root_, file), std::ios::binary);
    if (!stream) return failure("cannot open file", file);
    std::ostringstream contents;
    contents << stream.rdbuf();
    if (stream.bad()) return failure("cannot read file", file);
    out = contents.str();
    return Status::ok();
}
Status Storage::writeFileAtomic(const std::string& file, std::string_view contents) const {
    return writeNativeFileAtomic(fs::path(file), contents);
}
Status Storage::writeNativeFileAtomic(const fs::path& input, std::string_view contents) const {
    if (!isInsideRoot(input.string()) || input.filename().empty()) return failure("file is outside the storage root", input);
    const fs::path target = absoluteInput(root_, input);
    const Status parent = ensureDirectory(target.parent_path().string());
    if (!parent.isOk()) return parent;
    std::string pattern = target.string() + ".tmp-XXXXXX";
    std::vector<char> temporary(pattern.begin(), pattern.end());
    temporary.push_back('\0');
    const int fd = ::mkstemp(temporary.data());
    if (fd < 0) return failure("cannot create temporary file", target, std::strerror(errno));
    int savedError = 0;
    size_t written = 0;
    while (written < contents.size()) {
        const ssize_t amount = ::write(fd, contents.data() + written, contents.size() - written);
        if (amount < 0 && errno == EINTR) continue;
        if (amount <= 0) { savedError = amount < 0 ? errno : EIO; break; }
        written += static_cast<size_t>(amount);
    }
    if (!savedError && ::fsync(fd) != 0) savedError = errno;
    if (::close(fd) != 0 && !savedError) savedError = errno;
    if (!savedError && ::rename(temporary.data(), target.c_str()) != 0) savedError = errno;
    if (savedError) {
        ::unlink(temporary.data());
        return failure("atomic write failed", target, std::strerror(savedError));
    }
    return Status::ok();
}
Status Storage::writeJson(const std::string& file, const JsonValue& value) const {
    return writeFileAtomic(file, value.dump(2) + "\n");
}
Result<JsonValue> Storage::readJson(const std::string& file) const {
    std::string contents;
    const Status status = readFile(file, contents);
    if (!status.isOk()) return status.error();
    return JsonValue::parse(contents);
}
std::vector<std::string> Storage::listDirectory(const std::string& dir) const {
    std::vector<std::string> entries;
    if (!isInsideRoot(dir)) return entries;
    std::error_code ec;
    fs::directory_iterator it(absoluteInput(root_, dir), ec), end;
    while (!ec && it != end) {
        entries.push_back(it->path().filename().string());
        it.increment(ec);
    }
    if (ec) return {};
    std::sort(entries.begin(), entries.end());
    return entries;
}
bool Storage::exists(const std::string& file) const {
    std::error_code ec;
    return isInsideRoot(file) && fs::exists(absoluteInput(root_, file), ec) && !ec;
}
} // namespace zephyr::core
