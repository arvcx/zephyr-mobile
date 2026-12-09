// Link-only stand-ins. These must never be linked into the application.
#include "Core/Storage.hpp"

namespace zephyr::core {
namespace {
Error unavailable() { return Error(ErrorCode::STORAGE_UNAVAILABLE, "link probe has no storage"); }
}
Storage::Storage(std::string root) : root_(std::move(root)) {}
std::string Storage::defaultRoot() { return {}; }
std::string Storage::path(std::string_view) const { return {}; }
Result<JsonValue> Storage::readJson(const std::string&) const { return unavailable(); }
Status Storage::writeJson(const std::string&, const JsonValue&) const { return unavailable(); }
Result<std::string> SecureStorage::load(std::string_view) const { return unavailable(); }
Status SecureStorage::store(std::string_view, std::string_view) { return unavailable(); }
} // namespace zephyr::core
