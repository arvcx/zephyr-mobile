#include "Core/Update.hpp"

#include <algorithm>
#include <cctype>
#include <chrono>
#include <cstdlib>
#include <memory>
#include <utility>

#include "Core/Encoding.hpp"
#include "Core/EventBus.hpp"
#include "Core/Json.hpp"
#include "Core/LicenseKeys.hpp"
#include "Core/Logger.hpp"
#include "Core/TaskManager.hpp"
#include "Core/Version.hpp"
#include "Network/HttpClient.hpp"
#include "Protocol/Crypto.hpp"

namespace zephyr::core {

namespace {

constexpr const char* kSubsystem = "core.update";
constexpr const char* kUpdateAvailableEvent = "update.available";

int64_t nowUnix() {
    return static_cast<int64_t>(
        std::chrono::duration_cast<std::chrono::seconds>(
            std::chrono::system_clock::now().time_since_epoch())
            .count());
}

/// Reads a dotted numeric part, ignoring anything that is not a digit.
int parseNumericPart(std::string_view text) {
    int value = 0;
    for (const char character : text) {
        if (std::isdigit(static_cast<unsigned char>(character)) == 0) {
            break;
        }
        value = value * 10 + (character - '0');
        if (value > 1000000) {   // guard against absurd input
            return 1000000;
        }
    }
    return value;
}

} // namespace

const ReleaseAsset* ReleaseInfo::assetFor(std::string_view platform) const {
    for (const ReleaseAsset& asset : assets) {
        if (asset.platform == platform) {
            return &asset;
        }
    }
    return nullptr;
}

int compareVersions(std::string_view left, std::string_view right) noexcept {
    auto strip = [](std::string_view text) {
        if (!text.empty() && (text.front() == 'v' || text.front() == 'V')) {
            text.remove_prefix(1);
        }
        return text;
    };

    std::string_view a = strip(left);
    std::string_view b = strip(right);

    while (!a.empty() || !b.empty()) {
        const size_t aEnd = a.find('.');
        const size_t bEnd = b.find('.');
        const std::string_view aPart = aEnd == std::string_view::npos ? a : a.substr(0, aEnd);
        const std::string_view bPart = bEnd == std::string_view::npos ? b : b.substr(0, bEnd);

        const int aValue = parseNumericPart(aPart);
        const int bValue = parseNumericPart(bPart);
        if (aValue != bValue) {
            return aValue < bValue ? -1 : 1;
        }

        if (aEnd == std::string_view::npos && bEnd == std::string_view::npos) {
            break;
        }
        if (aEnd == std::string_view::npos) {
            a = {};
        } else {
            a.remove_prefix(aEnd + 1);
        }
        if (bEnd == std::string_view::npos) {
            b = {};
        } else {
            b.remove_prefix(bEnd + 1);
        }
    }
    return 0;
}

std::string currentPlatform() {
    return "windows";
}

Result<ReleaseInfo> parseReleaseInfo(std::string_view json) {
    Result<JsonValue> parsed = JsonValue::parse(json);
    if (parsed.hasError()) {
        return Error(ErrorCode::UPDATE_MANIFEST_MALFORMED, "update manifest is not valid json")
            .with("reason", std::string(parsed.error().message()));
    }
    const JsonValue& root = parsed.value();
    if (!root.isObject()) {
        return Error(ErrorCode::UPDATE_MANIFEST_MALFORMED, "update manifest must be an object");
    }

    ReleaseInfo info;
    if (root.contains("client_identity")) info.clientIdentity=root["client_identity"];
    info.version = root.contains("version") ? root.asObject().at("version").asString() : std::string();
    if (info.version.empty()) {
        return Error(ErrorCode::UPDATE_MANIFEST_MALFORMED, "update manifest has no version");
    }
    if (root.contains("notes")) {
        info.notes = root.asObject().at("notes").asString();
    }
    if (root.contains("published_at")) {
        info.publishedAt = root.asObject().at("published_at").asInt();
    }
    if (root.contains("assets") && root.asObject().at("assets").isArray()) {
        for (const JsonValue& entry : root.asObject().at("assets").asArray()) {
            if (!entry.isObject()) {
                continue;
            }
            ReleaseAsset asset;
            if (entry.contains("platform")) {
                asset.platform = entry.asObject().at("platform").asString();
            }
            if (entry.contains("url")) {
                asset.url = entry.asObject().at("url").asString();
            }
            if (entry.contains("sha256")) {
                asset.sha256 = entry.asObject().at("sha256").asString();
            }
            if (!asset.platform.empty() && !asset.url.empty()) {
                info.assets.push_back(std::move(asset));
            }
        }
    }
    return info;
}

Result<ReleaseInfo> parseSignedRelease(std::string_view json, std::string_view publicKeyPem) {
    Result<JsonValue> parsed = JsonValue::parse(json);
    if (parsed.hasError()) {
        return Error(ErrorCode::UPDATE_MANIFEST_MALFORMED, "update manifest is not valid json")
            .with("reason", std::string(parsed.error().message()));
    }
    const JsonValue& root = parsed.value();
    if (!root.isObject()) {
        return Error(ErrorCode::UPDATE_MANIFEST_MALFORMED, "update manifest must be an object");
    }

    // The signed envelope carries the release JSON as base64 in "payload" and
    // an RSASSA-PKCS1-SHA256 signature over those decoded bytes. The signature
    // is verified BEFORE anything inside the payload is looked at, so a
    // hostile manifest cannot reach the version comparison or the asset list.
    if (root.contains("payload") && root.contains("signature")) {
        const std::string payloadB64 = root.asObject().at("payload").asString();
        const std::string signatureB64 = root.asObject().at("signature").asString();
        // base64Decode is lenient (unknown characters skipped), which is safe
        // here: anything the decoder tolerates still has to survive the
        // signature check below, and anything it mangles fails there too.
        const std::vector<uint8_t> payload = base64Decode(payloadB64);
        const std::vector<uint8_t> signature = base64Decode(signatureB64);
        const std::string_view payloadView(reinterpret_cast<const char*>(payload.data()),
                                           payload.size());
        if (!crypto::verifyRsaSha256(payloadView,
                                     std::span<const uint8_t>(signature.data(),
                                                              signature.size()),
                                     publicKeyPem)) {
            return Error(ErrorCode::UPDATE_MANIFEST_SIGNATURE_INVALID,
                         "the update manifest signature did not verify against the release key");
        }
        Result<ReleaseInfo> info = parseReleaseInfo(payloadView);
        if (info.hasError()) {
            return info;
        }
        info.value().signedManifest = true;
        info.value().signatureVerified = true;
        return info;
    }

    // A legacy unsigned manifest: parsed, but never trusted. The caller says
    // so rather than letting an unverified sha256 read as a promise.
    Result<ReleaseInfo> info = parseReleaseInfo(json);
    if (info.hasValue()) {
        info.value().signedManifest = false;
        info.value().signatureVerified = false;
    }
    return info;
}

const char* toString(UpdateState state) noexcept {
    switch (state) {
    case UpdateState::Idle:
        return "idle";
    case UpdateState::Checking:
        return "checking";
    case UpdateState::UpToDate:
        return "up to date";
    case UpdateState::Available:
        return "update available";
    case UpdateState::Failed:
        return "failed";
    case UpdateState::Disabled:
        return "disabled";
    }
    return "unknown";
}

UpdateChecker::UpdateChecker(TaskManager* tasks, net::HttpClient* http, EventBus* bus)
    : tasks_(tasks), http_(http), bus_(bus), currentVersion_(ZEPHYR_VERSION_STRING) {}

UpdateChecker::~UpdateChecker() = default;

void UpdateChecker::setManifestUrl(std::string url) {
    std::lock_guard lock(mutex_);
    manifestUrl_ = std::move(url);
    if (manifestUrl_.empty() && state_ == UpdateState::Idle) {
        state_ = UpdateState::Disabled;
    }
}

std::string UpdateChecker::manifestUrl() const {
    std::lock_guard lock(mutex_);
    return manifestUrl_;
}

void UpdateChecker::setManifestPublicKey(std::string pem) {
    std::lock_guard lock(mutex_);
    manifestPublicKey_ = std::move(pem);
}

/// The effective verification key, WITHOUT locking: callers that already
/// hold mutex_ use this, because std::mutex is not recursive and the public
/// accessor below locks.
std::string UpdateChecker::resolvedManifestKeyLocked() const {
    if (!manifestPublicKey_.empty()) {
        return manifestPublicKey_;
    }
#ifndef NDEBUG
    // Development override, compiled out of Release: a release key can be
    // rehearsed without recompiling, the same policy as the license key
    // override in License.cpp.
    if (const char* override = std::getenv("ZEPHYR_MANIFEST_PUBLIC_KEY");
        override != nullptr && *override != '\0') {
        return std::string(override);
    }
#endif
    return keys::kManifestPublicKey;
}

std::string UpdateChecker::manifestPublicKey() const {
    std::lock_guard lock(mutex_);
    return resolvedManifestKeyLocked();
}

bool UpdateChecker::signatureTrusted() const {
    std::lock_guard lock(mutex_);
    return release_.has_value() && release_->signatureVerified;
}

void UpdateChecker::setCurrentVersion(std::string version) {
    std::lock_guard lock(mutex_);
    currentVersion_ = std::move(version);
}

std::string UpdateChecker::currentVersion() const {
    std::lock_guard lock(mutex_);
    return currentVersion_;
}

void UpdateChecker::setMinimumInterval(uint64_t seconds) {
    std::lock_guard lock(mutex_);
    minimumIntervalSeconds_ = seconds;
}

uint64_t UpdateChecker::minimumInterval() const {
    std::lock_guard lock(mutex_);
    return minimumIntervalSeconds_;
}

Status UpdateChecker::checkNow() {
    std::string url;
    {
        std::lock_guard lock(mutex_);
        if (manifestUrl_.empty()) {
            state_ = UpdateState::Disabled;
            return Error(ErrorCode::UPDATE_DISABLED, "no update manifest is configured");
        }
        if (inFlight_) {
            return Error(ErrorCode::UPDATE_CHECK_IN_PROGRESS, "an update check is already running");
        }
        const int64_t now = nowUnix();
        if (lastCheckUnix_ != 0 && minimumIntervalSeconds_ > 0 &&
            now - lastCheckUnix_ < static_cast<int64_t>(minimumIntervalSeconds_)) {
            // Too soon: report the cached answer instead of hitting the server.
            return Status::ok();
        }
        inFlight_ = true;
        lastAttemptUnix_ = now;
        state_ = UpdateState::Checking;
        lastError_ = Error();
        url = manifestUrl_;
    }

    if (tasks_ == nullptr || http_ == nullptr) {
        std::lock_guard lock(mutex_);
        inFlight_ = false;
        state_ = UpdateState::Failed;
        lastError_ = Error(ErrorCode::UPDATE_DISABLED, "no task manager or http client available");
        return lastError_;
    }

    const Status submitted = tasks_->submit([this, url] { runCheck(url); });
    if (!submitted.isOk()) {
        std::lock_guard lock(mutex_);
        inFlight_ = false;
        state_ = UpdateState::Failed;
        lastError_ = submitted.error();
        return submitted;
    }
    return Status::ok();
}

void UpdateChecker::runCheck(std::string url) {
    LUM_DEBUG(kSubsystem, "checking %s", url.c_str());
    std::string key;
    {
        std::lock_guard lock(mutex_);
        key = resolvedManifestKeyLocked();
    }

    Result<net::HttpResponse> response = http_->get(url, 10000);
    Error error;
    std::optional<ReleaseInfo> parsed;
    if (response.hasError()) {
        error = response.error();
    } else if (!response.value().ok()) {
        error = Error(ErrorCode::UPDATE_CHECK_FAILED, "update endpoint returned an error status")
                    .with("status", std::to_string(response.value().statusCode));
    } else {
        Result<ReleaseInfo> manifest = parseSignedRelease(response.value().body, key);
        if (manifest.hasError()) {
            error = manifest.error();
        } else {
            parsed = manifest.value();
        }
    }

    bool announce = false;
    {
        std::lock_guard lock(mutex_);
        inFlight_ = false;
        lastCheckUnix_ = nowUnix();
        if (error) {
            state_ = UpdateState::Failed;
            lastError_ = error;
            LUM_WARN(kSubsystem, "update check failed: %s", error.toString().c_str());
        } else {
            lastError_ = Error();
            if (!parsed->signatureVerified) {
                // An unsigned manifest is a courtesy, not a trust anchor: the
                // sha256 beside an asset is only as honest as the host that
                // served this body. Named at WARN so a self-hosted mirror
                // that never signed a manifest is visible in the log.
                LUM_WARN(kSubsystem,
                         "the update manifest at %s is unsigned; its asset hashes are not "
                         "verified against the release key",
                         url.c_str());
            } else {
                LUM_INFO(kSubsystem, "the update manifest signature verified against the release key");
            }
            const int order = compareVersions(parsed->version, currentVersion_);
            if (order > 0) {
                state_ = UpdateState::Available;
                release_ = parsed;
                announce = true;
                LUM_INFO(kSubsystem, "update available: %s (running %s)", parsed->version.c_str(),
                         currentVersion_.c_str());
            } else {
                state_ = UpdateState::UpToDate;
                release_.reset();
            }
        }
    }

    if (announce && bus_ != nullptr) {
        // Published from the worker thread; the UI reads the snapshot under the
        // checker's own lock, so no UI state is touched from here.
        auto event = std::make_shared<StatusEvent>(kUpdateAvailableEvent, "1");
        bus_->publishDeferred(std::move(event));
    }
}

UpdateState UpdateChecker::state() const {
    std::lock_guard lock(mutex_);
    return state_;
}

std::optional<ReleaseInfo> UpdateChecker::release() const {
    std::lock_guard lock(mutex_);
    return release_;
}

Error UpdateChecker::lastError() const {
    std::lock_guard lock(mutex_);
    return lastError_;
}

int64_t UpdateChecker::lastCheckUnix() const {
    std::lock_guard lock(mutex_);
    return lastCheckUnix_;
}

bool UpdateChecker::updateAvailable() const {
    std::lock_guard lock(mutex_);
    return state_ == UpdateState::Available && release_.has_value();
}

} // namespace zephyr::core
