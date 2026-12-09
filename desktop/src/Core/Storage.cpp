#include "Core/Storage.hpp"

#include <algorithm>
#include <atomic>
#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <mutex>
#include <sstream>
#include <system_error>

#include "Core/Encoding.hpp"

#include <windows.h>
#include <wincrypt.h>
#include <dpapi.h>
#include <shlobj.h>

namespace zephyr::core {
namespace fs = std::filesystem;

namespace {

std::atomic<uint64_t> g_tempCounter{0};

std::string uniqueSuffix() {
    const uint64_t ticket = g_tempCounter.fetch_add(1) + 1;
    return std::to_string(static_cast<unsigned long long>(
        GetCurrentProcessId()
        )) + "-" + std::to_string(ticket);
}


void restrictPermissions(const std::string&) {
    // DPAPI already scopes the payload to the current user account.
}


} // namespace


// ---------------------------------------------------------------------------
// Storage
// ---------------------------------------------------------------------------

namespace {
/// Empty unless an explicit override was given. Deliberately a namespace-scope
/// global rather than a static member so it is visible to every Storage
/// instance without a header dependency.
std::string g_defaultRootOverride;

/// Current name of the per-user profile folder, and the name it carried before
/// the project was renamed. Kept next to each other so the migration and the
/// default path cannot drift apart.
constexpr const char* kProfileFolderName = "Zephyr";
constexpr const char* kLegacyFolderName = "Sylphie";

/// `<platform user data>/<leaf>`, without consulting any override.
std::string platformProfileRoot(const char* leaf) {
    if (const char* appData = std::getenv("LOCALAPPDATA"); appData != nullptr && *appData != '\0') {
        return (fs::path(appData) / leaf).string();
    }
    if (const char* userProfile = std::getenv("USERPROFILE"); userProfile != nullptr && *userProfile != '\0') {
        return (fs::path(userProfile) / "AppData" / "Local" / leaf).string();
    }
    return {};
}
} // namespace

void Storage::setDefaultRoot(std::string root) { g_defaultRootOverride = std::move(root); }

std::string Storage::executableDirectory() {
    std::string path;
    char buffer[MAX_PATH] = {};
    const DWORD length = GetModuleFileNameA(nullptr, buffer, MAX_PATH);
    if (length == 0 || length >= MAX_PATH) {
        return {};
    }
    path.assign(buffer, length);
    const size_t slash = path.find_last_of("/\\");
    if (slash == std::string::npos) {
        return {};
    }
    return path.substr(0, slash);
}

std::string Storage::defaultRoot() {
    // Set by an explicit override / ZEPHYR_HOME plumbing in
    // Application::startup. Highest priority, because a caller that asked for a
    // specific root must get it.
    if (!g_defaultRootOverride.empty()) {
        return g_defaultRootOverride;
    }
    if (const char* override = std::getenv("ZEPHYR_HOME"); override != nullptr && *override != '\0') {
        return override;
    }
    std::string platform = platformProfileRoot(kProfileFolderName);
    // Neither platform variable is set: keep a relative folder rather than an
    // empty root, which several callers treat as "no storage at all".
    return platform.empty() ? std::string(kProfileFolderName) : platform;
}

Storage::LegacyProfileMigration Storage::migrateLegacyProfile() {
    LegacyProfileMigration result;

    const std::string target = defaultRoot();
    const std::string platform = platformProfileRoot(kProfileFolderName);
    if (target.empty() || platform.empty()) {
        return result;
    }
    // An explicit root is someone's deliberate directory (a test copy, a
    // portable install). Never seed it from the real profile.
    if (fs::path(target) != fs::path(platform)) {
        return result;
    }

    const std::string legacy = platformProfileRoot(kLegacyFolderName);
    if (legacy.empty()) {
        return result;
    }

    std::error_code ec;
    if (!fs::is_directory(legacy, ec)) {
        return result;
    }
    ec.clear();
    // Never merge into a profile that already exists. A half-migrated or
    // re-created root wins over the old folder, because the old folder may be
    // stale and merging the two would produce a fleet nobody configured.
    if (fs::exists(target, ec)) {
        return result;
    }

    result.attempted = true;
    result.from = legacy;
    result.to = target;

    ec.clear();
    fs::copy(legacy, target, fs::copy_options::recursive | fs::copy_options::overwrite_existing, ec);
    if (ec) {
        result.error = ec.message();
        // A partially copied profile is worse than none: the next launch would
        // see the directory, skip the migration and run with missing files.
        std::error_code ignored;
        fs::remove_all(target, ignored);
        return result;
    }

    // Two names changed with the rename, and a straight copy would leave the
    // app looking at neither: it reads `config/zephyr.json` and writes
    // `logs/zephyr.log`.
    const auto renameIfPresent = [](const fs::path& from, const fs::path& to) {
        std::error_code error;
        if (fs::is_regular_file(from, error)) {
            error.clear();
            fs::rename(from, to, error);
        }
    };
    const fs::path copied(target);
    renameIfPresent(copied / "config" / "sylphie.json", copied / "config" / "zephyr.json");

    // The log sink rotates by appending `.0`, `.1`, ... to the same base name,
    // so every file that starts with the old name moves with it.
    std::error_code scanError;
    const fs::path logs = copied / "logs";
    if (fs::is_directory(logs, scanError)) {
        for (const auto& entry : fs::directory_iterator(logs, scanError)) {
            const std::string name = entry.path().filename().string();
            if (name.rfind("sylphie.log", 0) != 0) {
                continue;
            }
            std::error_code renameError;
            fs::rename(entry.path(), logs / ("zephyr.log" + name.substr(11)), renameError);
        }
    }

    result.copied = true;
    return result;
}

Storage::Storage(std::string root) : root_(std::move(root)) {
    while (root_.size() > 1 && (root_.back() == '/' || root_.back() == '\\')) {
        root_.pop_back();
    }
}

Status Storage::ensureDirectory(const std::string& path) const {
    std::error_code ec;
    fs::create_directories(path, ec);
    if (ec && !fs::is_directory(path)) {
        return Error(ErrorCode::STORAGE_UNAVAILABLE, "cannot create directory: " + path)
            .with("path", path)
            .with("reason", ec.message());
    }
    return Status::ok();
}

Status Storage::ensureLayout() const {
    for (const std::string& dir :
         {configDir(), botsDir(), scriptsDir(), logsDir(), cacheDir(), dataDir()}) {
        Status status = ensureDirectory(dir);
        if (!status.isOk()) {
            return status;
        }
    }
    return Status::ok();
}

std::string Storage::configDir() const { return path("config"); }
std::string Storage::botsDir() const { return path("bots"); }
std::string Storage::scriptsDir() const { return path("scripts"); }
std::string Storage::logsDir() const { return path("logs"); }
std::string Storage::cacheDir() const { return path("cache"); }
std::string Storage::dataDir() const { return path("data"); }

std::string Storage::path(std::string_view relative) const {
    return (fs::path(root_) / std::string(relative)).string();
}

bool Storage::isInsideRoot(std::string_view candidate) const {
    if (candidate.empty()) {
        return false;
    }
    std::error_code ec;
    const fs::path base = fs::weakly_canonical(fs::path(root_), ec);
    if (ec) {
        return false;
    }
    // A relative candidate is interpreted the way path() would interpret it,
    // otherwise "config/zephyr.json" would be resolved against the current
    // working directory and always look like an escape attempt.
    const fs::path raw(candidate);
    const fs::path target = fs::weakly_canonical(raw.is_absolute() ? raw : fs::path(root_) / raw, ec);
    if (ec) {
        return false;
    }
    const auto baseString = base.generic_string();
    const auto targetString = target.generic_string();
    return targetString == baseString ||
           (targetString.size() > baseString.size() &&
            targetString.compare(0, baseString.size(), baseString) == 0 &&
            targetString[baseString.size()] == '/');
}

Status Storage::readFile(const std::string& path, std::string& out) const {
    std::ifstream stream(path, std::ios::binary);
    if (!stream.is_open()) {
        return Error(ErrorCode::STORAGE_UNAVAILABLE, "cannot open file: " + path).with("path", path);
    }
    std::ostringstream buffer;
    buffer << stream.rdbuf();
    out = buffer.str();
    return Status::ok();
}

Status Storage::writeFileAtomic(const std::string& path, std::string_view contents) const {
    return writeNativeFileAtomic(fs::path(path), contents);
}

Status Storage::writeNativeFileAtomic(const fs::path& target, std::string_view contents) const {
    const auto utf8 = target.u8string();
    const std::string path(utf8.begin(), utf8.end());
    std::error_code ec;
    if (!target.parent_path().empty()) {
        fs::create_directories(target.parent_path(), ec);
        if (ec) return Error(ErrorCode::STORAGE_UNAVAILABLE, "cannot create parent directory")
            .with("path", path).with("reason", ec.message());
    }

    fs::path tempPath = target;
    tempPath += ".tmp-" + uniqueSuffix();
    {
        std::ofstream stream(tempPath, std::ios::binary | std::ios::trunc);
        if (!stream.is_open()) {
            return Error(ErrorCode::STORAGE_UNAVAILABLE, "cannot open temporary file for writing")
                .with("path", path);
        }
        stream.write(contents.data(), static_cast<std::streamsize>(contents.size()));
        stream.close();
        if (!stream.good()) {
            std::error_code ignored;
            fs::remove(tempPath, ignored);
            return Error(ErrorCode::STORAGE_UNAVAILABLE, "write failed").with("path", path);
        }
    }

    fs::rename(tempPath, target, ec);
    if (ec) {
        // The temporary file is in the same directory. If replacement fails,
        // keep the previous file intact and report the original error.
        std::error_code ignored;
        fs::remove(tempPath, ignored);
        return Error(ErrorCode::STORAGE_UNAVAILABLE, "cannot replace file: " + path)
            .with("path", path)
            .with("reason", ec.message());
    }
    return Status::ok();
}

Status Storage::writeJson(const std::string& path, const JsonValue& value) const {
    return writeFileAtomic(path, value.dump(2) + "\n");
}

Result<JsonValue> Storage::readJson(const std::string& path) const {
    return JsonValue::parseFile(path);
}

std::vector<std::string> Storage::listDirectory(const std::string& path) const {
    std::vector<std::string> entries;
    std::error_code ec;
    if (!fs::is_directory(path, ec)) {
        return entries;
    }
    for (const auto& entry : fs::directory_iterator(path, ec)) {
        entries.push_back(entry.path().filename().string());
    }
    std::sort(entries.begin(), entries.end());
    return entries;
}

bool Storage::exists(const std::string& path) const {
    std::error_code ec;
    return fs::exists(path, ec);
}


// ---------------------------------------------------------------------------
// SecureStorage
// ---------------------------------------------------------------------------

namespace {

std::mutex g_secretsMutex;

} // namespace

SecureStorage::SecureStorage(std::string secretsPath) : secretsPath_(std::move(secretsPath)) {
}


Status SecureStorage::store(std::string_view key, std::string_view secret) {
    if (key.empty()) {
        return Error(ErrorCode::INVALID_ARGUMENT, "credential key must not be empty");
    }
    std::lock_guard lock(g_secretsMutex);

    Result<JsonValue> document = JsonValue::parseFile(secretsPath_);
    JsonValue root = document.hasValue() && document.value().isObject() ? document.value() : JsonValue::object();

    // DPAPI protects data bound to the current user account.
    DATA_BLOB input{};
    input.pbData = reinterpret_cast<BYTE*>(const_cast<char*>(secret.data()));
    input.cbData = static_cast<DWORD>(secret.size());
    DATA_BLOB output{};
    if (!CryptProtectData(&input, L"Zephyr", nullptr, nullptr, nullptr, CRYPTPROTECT_UI_FORBIDDEN, &output)) {
        return Error(ErrorCode::PERMISSION_DENIED, "CryptProtectData failed")
            .with("key", std::string(key))
            .with("win32", std::to_string(GetLastError()));
    }
    std::string protectedBytes(reinterpret_cast<char*>(output.pbData), output.cbData);
    LocalFree(output.pbData);
    root.set(std::string(key), JsonValue(base64Encode(protectedBytes)));

    std::string text = root.dump(2) + "\n";
    std::error_code ec;
    fs::create_directories(fs::path(secretsPath_).parent_path(), ec);
    {
        std::ofstream stream(secretsPath_, std::ios::binary | std::ios::trunc);
        if (!stream.is_open()) {
            return Error(ErrorCode::STORAGE_UNAVAILABLE, "cannot open secrets file: " + secretsPath_);
        }
        stream << text;
    }
    restrictPermissions(secretsPath_);
    return Status::ok();
}

Result<std::string> SecureStorage::load(std::string_view key) const {
    if (key.empty()) {
        return Error(ErrorCode::INVALID_ARGUMENT, "credential key must not be empty");
    }
    std::lock_guard lock(g_secretsMutex);

    Result<JsonValue> document = JsonValue::parseFile(secretsPath_);
    if (document.hasError()) {
        return document.error().with("key", std::string(key));
    }
    const JsonValue& entry = document.value()[key];
    if (!entry.isString()) {
        return Error(ErrorCode::BOT_CREDENTIALS_MISSING, "no credential stored for key")
            .with("key", std::string(key));
    }

    const std::vector<uint8_t> protectedBytes = base64Decode(entry.asString());
    DATA_BLOB input{};
    input.pbData = const_cast<BYTE*>(protectedBytes.data());
    input.cbData = static_cast<DWORD>(protectedBytes.size());
    DATA_BLOB output{};
    if (!CryptUnprotectData(&input, nullptr, nullptr, nullptr, nullptr, CRYPTPROTECT_UI_FORBIDDEN, &output)) {
        return Error(ErrorCode::PERMISSION_DENIED, "CryptUnprotectData failed")
            .with("key", std::string(key))
            .with("win32", std::to_string(GetLastError()));
    }
    std::string secret(reinterpret_cast<char*>(output.pbData), output.cbData);
    LocalFree(output.pbData);
    return secret;
}

Status SecureStorage::erase(std::string_view key) {
    std::lock_guard lock(g_secretsMutex);
    Result<JsonValue> document = JsonValue::parseFile(secretsPath_);
    if (document.hasError()) {
        return document.error();
    }
    JsonValue root = document.value();
    if (!root.erase(key)) {
        return Error(ErrorCode::BOT_CREDENTIALS_MISSING, "no credential stored for key")
            .with("key", std::string(key));
    }
    std::error_code ec;
    fs::create_directories(fs::path(secretsPath_).parent_path(), ec);
    std::ofstream stream(secretsPath_, std::ios::binary | std::ios::trunc);
    if (!stream.is_open()) {
        return Error(ErrorCode::STORAGE_UNAVAILABLE, "cannot open secrets file: " + secretsPath_);
    }
    stream << root.dump(2) << '\n';
    return Status::ok();
}

} // namespace zephyr::core
