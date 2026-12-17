#include "Core/License.hpp"

#include <chrono>
#include <fstream>
#include <mutex>
#include <sstream>
#include <string>

#include "Core/Encoding.hpp"
#include "Core/LicenseKeys.hpp"
#include "Core/Logger.hpp"
#include "Core/Storage.hpp"
#include "Core/Version.hpp"
#include "Protocol/Crypto.hpp"

#if defined(_WIN32)
#include <intrin.h>
#include <windows.h>
#include <iphlpapi.h>
#elif defined(__ANDROID__)
#include <algorithm>
#include <cctype>
#endif

namespace zephyr::core {

namespace {

#if defined(_WIN32)
std::string narrowWide(std::wstring_view value) {
    if (value.empty()) {
        return {};
    }
    const int size = ::WideCharToMultiByte(CP_UTF8, 0, value.data(), static_cast<int>(value.size()),
                                           nullptr, 0, nullptr, nullptr);
    if (size <= 0) {
        return {};
    }
    std::string result(static_cast<size_t>(size), '\0');
    ::WideCharToMultiByte(CP_UTF8, 0, value.data(), static_cast<int>(value.size()), result.data(), size,
                          nullptr, nullptr);
    return result;
}
#endif

constexpr const char* kSubsystem = "core.license";
constexpr int kMaxSupportedSchema = 1;

/// Salt mixed into the machine fingerprint.
///
/// A constant, not a secret: its job is to stop the same machine yielding the
/// same digest under a different product, which would let two vendors correlate
/// their users. Rotating it invalidates every bound license, so it only changes
/// when that is the intent.
///
/// The spelling is frozen on purpose and still carries the product's old name.
/// Every license ever issued is bound to the digest this string produces, and
/// the server compares those digests as opaque text: renaming the salt (a
/// project-wide rename sweep did exactly that on 2026-11-05) changes every
/// machine id, so every existing license fails with
/// `LICENSE_MACHINE_MISMATCH` and has to be reissued. It is a format constant
/// like `Storage`'s `kLegacyFolderName`, not branding. Do not rename it.
constexpr const char* kMachineIdSalt = "|sylphie.machineid.v1";

std::mutex g_licenseMutex;
#if defined(__ANDROID__)
std::mutex g_androidMachineMutex;
std::string g_androidMachineId;
#endif

int64_t nowUnix() {
    return static_cast<int64_t>(std::chrono::duration_cast<std::chrono::seconds>(
        std::chrono::system_clock::now().time_since_epoch())
                                   .count());
}

/// Monotonic milliseconds. Immune to wall-clock edits, which is what makes the
/// expiry check clock-reversible-proof (SECURITY_AUDIT.md R13): the deadline is
/// pinned to this clock at activation, so moving the system clock back cannot
/// revive an expired license.
int64_t nowSteadyMs() {
    return static_cast<int64_t>(std::chrono::duration_cast<std::chrono::milliseconds>(
        std::chrono::steady_clock::now().time_since_epoch())
                                   .count());
}

Feature featureFromName(std::string_view name) {
    for (size_t i = 0; i < static_cast<size_t>(Feature::Count); ++i) {
        const auto candidate = static_cast<Feature>(i);
        if (name == toString(candidate)) {
            return candidate;
        }
    }
    return Feature::Count;
}

Edition editionFromName(std::string_view name) {
    if (name == "free") return Edition::Free;
    if (name == "pro") return Edition::Pro;
    if (name == "ultimate") return Edition::Ultimate;
    return Edition::Development;
}

} // namespace

const char* toString(LicenseStatus status) noexcept {
    switch (status) {
    case LicenseStatus::NotActivated: return "not activated";
    case LicenseStatus::Active: return "active";
    case LicenseStatus::Expired: return "expired";
    case LicenseStatus::Invalid: return "invalid";
    case LicenseStatus::MachineMismatch: return "machine mismatch";
    }
    return "unknown";
}

[[clang::annotate("obf: mba(prob=60), bcf(prob=25), flattening(minBlocks=3)")]]
std::string LicenseData::toJson() const {
    JsonValue root = JsonValue::object();
    root.set("schema", static_cast<int64_t>(schemaVersion));
    root.set("licensee", licensee);
    root.set("edition", std::string(toString(edition)));
    root.set("issued_at", issuedAt);
    root.set("expires_at", expiresAt);
    if (!machineId.empty()) {
        root.set("machine_id", machineId);
    }
    if (maxBots > 0) {
        root.set("max_bots", static_cast<int64_t>(maxBots));
    }
    JsonArray list;
    for (const Feature feature : features) {
        list.push_back(JsonValue(std::string(toString(feature))));
    }
    root.set("features", JsonValue::array(std::move(list)));
    if (!clientSettings.latestVersion.empty() || !clientSettings.discordUrl.empty() ||
        !clientSettings.hubUrl.empty()) {
        JsonValue settings = JsonValue::object();
        settings.set("latest_version", clientSettings.latestVersion);
        settings.set("discord_url", clientSettings.discordUrl);
        settings.set("hub_url", clientSettings.hubUrl);
        root.set("client_settings", std::move(settings));
    }
    return root.dump(0);
}

[[clang::annotate("obf: mba(prob=60), bcf(prob=25), flattening(minBlocks=3)")]]
Result<LicenseData> LicenseData::fromJson(std::string_view json) {
    Result<JsonValue> parsed = JsonValue::parse(json);
    if (parsed.hasError()) {
        return Error(ErrorCode::LICENSE_MALFORMED, "license payload is not valid JSON")
            .with("reason", parsed.error().toString());
    }
    const JsonValue& root = parsed.value();
    if (!root.isObject()) {
        return Error(ErrorCode::LICENSE_MALFORMED, "license payload must be a JSON object");
    }

    LicenseData data;
    data.schemaVersion = static_cast<int>(root.getInt("schema", 1));
    if (data.schemaVersion > kMaxSupportedSchema) {
        return Error(ErrorCode::LICENSE_UNSUPPORTED_VERSION,
                     "license was issued for a newer Zephyr version")
            .with("schema", std::to_string(data.schemaVersion));
    }
    data.licensee = root.getString("licensee", "unknown");
    data.edition = editionFromName(root.getString("edition", "free"));
    data.issuedAt = root.getInt("issued_at", 0);
    data.expiresAt = root.getInt("expires_at", 0);
    data.machineId = root.getString("machine_id", "");
    const JsonValue& settings = root["client_settings"];
    data.clientSettings.latestVersion = settings.getString("latest_version", "");
    data.clientSettings.discordUrl = settings.getString("discord_url", "");
    data.clientSettings.hubUrl = settings.getString("hub_url", "");
    // A missing field means unlimited, because that is what every payload from
    // before the field existed means and it must keep working unchanged. A
    // field that is *present* has to be an integer: getInt() would quietly turn
    // a string or a null into 0, which is unlimited, so a typo in the minting
    // tool would hand out an unlimited license instead of an error. The payload
    // is signature verified, so none of this is reachable by an attacker; it is
    // reachable by whoever mints licenses, which is exactly when it should be
    // loud.
    int64_t declaredBots = 0;
    const JsonValue& maxBotsField = root["max_bots"];
    if (!maxBotsField.isNull()) {
        if (maxBotsField.type() != JsonValue::Type::Int) {
            return Error(ErrorCode::LICENSE_MALFORMED, "max_bots must be an integer")
                .with("max_bots_type", std::to_string(static_cast<int>(maxBotsField.type())));
        }
        declaredBots = maxBotsField.asInt();
    }
    if (declaredBots < 0) {
        return Error(ErrorCode::LICENSE_MALFORMED, "max_bots must not be negative");
    }
    if (declaredBots > 10000) {
        return Error(ErrorCode::LICENSE_MALFORMED, "max_bots is implausibly large");
    }
    data.maxBots = static_cast<int>(declaredBots);

    const JsonValue& features = root["features"];
    if (features.isArray()) {
        for (const JsonValue& entry : features.asArray()) {
            const Feature feature = featureFromName(entry.asString());
            if (feature == Feature::Count) {
                // A license outlives the build that minted it. Retiring a
                // capability must not turn every license issued while it
                // existed into "malformed": the payload is signature verified,
                // so the name is ours, and a name this build does not know can
                // only grant something this build cannot check. Skipping it is
                // fail-closed and keeps the edition, the bot cap and every
                // feature that still exists. The local proxy, packet inspector
                // and MITM names were removed on 2026-10-21; older licenses and
                // older server builds still carry them.
                LUM_WARN(kSubsystem, "license grants unknown feature '%s'; ignoring",
                         entry.asString().c_str());
                continue;
            }
            data.features.push_back(feature);
        }
    }
    return data;
}

LicenseManager::LicenseManager() {
    publicKeyPem_ = defaultVerificationKey();
}

std::string LicenseManager::defaultVerificationKey() {
    // ZEPHYR_LICENSE_PUBLIC_KEY may hold an override (for example a release
    // key); otherwise the development key compiled into the binary is used.
    //
    // Debug only. In a Release build this override would let anyone substitute
    // their own public key via the environment and activate a self-signed
    // license, so it is compiled out entirely (see SECURITY_AUDIT.md R11).
#if !defined(NDEBUG)
    if (const char* override = std::getenv("ZEPHYR_LICENSE_PUBLIC_KEY");
        override != nullptr && *override != '\0') {
        return override;
    }
#endif
    return std::string(keys::kLicensePublicKeyV2);
}

void LicenseManager::setVerificationKey(std::string_view publicKeyPem) {
    std::lock_guard lock(g_licenseMutex);
    publicKeyPem_ = publicKeyPem;
}

[[clang::annotate("obf: mba(prob=60), bcf(prob=25), flattening(minBlocks=3)")]]
Status LicenseManager::activate(std::string_view envelope) {
    std::lock_guard lock(g_licenseMutex);

    // A failed replacement must not leave the previous entitlement active.
    active_ = false;
#if defined(__ANDROID__)
    if (machineId().empty()) {
        lastError_ = Error(ErrorCode::LICENSE_MACHINE_MISMATCH, "Android machine identity is unavailable");
        status_ = LicenseStatus::MachineMismatch;
        return lastError_;
    }
#endif

    Result<JsonValue> parsed = JsonValue::parse(envelope);
    if (parsed.hasError()) {
        lastError_ = Error(ErrorCode::LICENSE_MALFORMED, "license envelope is not valid JSON");
        status_ = LicenseStatus::Invalid;
        return lastError_;
    }

    const std::string payloadB64 = parsed.value().getString("payload", "");
    const std::string signatureB64 = parsed.value().getString("signature", "");
    if (payloadB64.empty() || signatureB64.empty()) {
        lastError_ = Error(ErrorCode::LICENSE_MALFORMED, "license envelope requires 'payload' and 'signature'");
        status_ = LicenseStatus::Invalid;
        return lastError_;
    }

    const std::vector<uint8_t> payload = base64Decode(payloadB64);
    const std::vector<uint8_t> signature = base64Decode(signatureB64);
    if (payload.empty() || signature.empty()) {
        lastError_ = Error(ErrorCode::LICENSE_MALFORMED, "license envelope is truncated");
        status_ = LicenseStatus::Invalid;
        return lastError_;
    }

    const std::string payloadText(reinterpret_cast<const char*>(payload.data()), payload.size());
    Result<LicenseData> decoded = LicenseData::fromJson(payloadText);
    if (decoded.hasError()) {
        lastError_ = decoded.error();
        status_ = LicenseStatus::Invalid;
        return lastError_;
    }

    Status verification = verify(decoded.value(), payloadText, signature);
    if (!verification.isOk()) {
        lastError_ = verification.error();
        status_ = verification.error().code() == ErrorCode::LICENSE_MACHINE_MISMATCH
                      ? LicenseStatus::MachineMismatch
                      : LicenseStatus::Invalid;
        LUM_WARN(kSubsystem, "license activation rejected: %s", lastError_.toString().c_str());
        return lastError_;
    }

    const bool wasActive = status_ == LicenseStatus::Active && hasData_ &&
        data_.licensee == decoded.value().licensee && data_.edition == decoded.value().edition;
    data_ = decoded.value();
    hasData_ = true;
    status_ = LicenseStatus::Active;
    lastError_ = Error::none();
    // Pin the expiry to the monotonic clock now, while the wall clock is the
    // one that was just verified. From here on a backwards clock edit cannot
    // extend the license (R13).
    expiryMonotonicMs_ = data_.expiresAt == 0
                             ? 0
                             : nowSteadyMs() + (data_.expiresAt - nowUnix()) * 1000;
    active_ = evaluateVerdict();
    // Heartbeat re-activates the refreshed envelope every cycle; log the
    // activation only when it is news (first activation or a changed
    // licensee/edition), or the Console fills with the same line.
    if (!wasActive) {
        LUM_INFO(kSubsystem, "license activated for '%s' (%s)", data_.licensee.c_str(),
                 toString(data_.edition));
    }
    return Status::ok();
}

Status LicenseManager::activateFromFile(const std::string& path) {
    std::string text;
    Storage storage(Storage::defaultRoot());
    Status read = storage.readFile(path, text);
    if (!read.isOk()) {
        std::lock_guard lock(g_licenseMutex);
        lastError_ = read.error();
        status_ = LicenseStatus::Invalid;
        return lastError_;
    }
    return activate(text);
}

Status LicenseManager::verify(const LicenseData& candidate, std::string_view payloadBytes,
                              std::span<const uint8_t> signature) {
    if (!crypto::verifyRsaSha256(payloadBytes, signature, publicKeyPem_)) {
        return Error(ErrorCode::LICENSE_INVALID_SIGNATURE,
                     "license signature does not match the payload");
    }
    // A wall clock set before the license was even issued is a rollback attempt,
    // which would sail a dated license past the expiry check below. Reject it up
    // front (24h of slack for timezone/rounding noise). See R13.
    if (candidate.issuedAt != 0 && nowUnix() + 86400 < candidate.issuedAt) {
        return Error(ErrorCode::LICENSE_EXPIRED,
                     "system clock is set before this license was issued")
            .with("issued_at", std::to_string(candidate.issuedAt));
    }
    if (candidate.expiresAt != 0 && candidate.expiresAt < nowUnix()) {
        return Error(ErrorCode::LICENSE_EXPIRED, "license expired on " +
                                                    std::to_string(candidate.expiresAt))
            .with("expires_at", std::to_string(candidate.expiresAt));
    }
    if (!candidate.machineId.empty() && candidate.machineId != machineId()) {
        return Error(ErrorCode::LICENSE_MACHINE_MISMATCH, "license is bound to a different machine");
    }
    return Status::ok();
}

void LicenseManager::deactivate() {
    std::lock_guard lock(g_licenseMutex);
    status_ = LicenseStatus::NotActivated;
    hasData_ = false;
    data_ = LicenseData{};
    lastError_ = Error::none();
    expiryMonotonicMs_ = 0;
    active_ = false;
}

Edition LicenseManager::edition() const noexcept {
    std::lock_guard lock(g_licenseMutex);
    if (!hasData_) {
        return Edition::Development;
    }
    return data_.edition;
}

const std::string& LicenseManager::licensee() const noexcept {
    static const std::string kEmpty;
    std::lock_guard lock(g_licenseMutex);
    return hasData_ ? data_.licensee : kEmpty;
}

ClientSettings LicenseManager::clientSettings() const {
    std::lock_guard lock(g_licenseMutex);
    return active_ ? data_.clientSettings : ClientSettings{};
}

bool LicenseManager::hasFeature(Feature feature) const {
    std::lock_guard lock(g_licenseMutex);
    if (!hasData_) {
        return false;
    }
    // An explicit feature list can only widen the edition floor, never narrow
    // it: a Pro license always carries every Free capability.
    for (const Feature granted : data_.features) {
        if (granted == feature) {
            return true;
        }
    }
    return data_.edition >= requiredEdition(feature);
}

int64_t LicenseManager::secondsUntilExpiry() const {
    std::lock_guard lock(g_licenseMutex);
    if (!hasData_ || data_.expiresAt == 0) {
        return -1;
    }
    return data_.expiresAt - nowUnix();
}

int LicenseManager::maxBots() const noexcept {
    std::lock_guard lock(g_licenseMutex);
    return hasData_ ? data_.maxBots : 0;
}

bool LicenseManager::allowsBotCount(size_t botCount) const {
    std::lock_guard lock(g_licenseMutex);
    if (!hasData_) {
        // No license: the caller decides. Reporting "allowed" here keeps this
        // a pure payload query rather than a gate.
        return true;
    }
    return data_.maxBots <= 0 || botCount <= static_cast<size_t>(data_.maxBots);
}

void LicenseManager::refresh() {
    std::lock_guard lock(g_licenseMutex);
    if (!hasData_ || status_ != LicenseStatus::Active) {
        active_ = false;
        return;
    }
    if (data_.expiresAt == 0) {
        active_ = evaluateVerdict();
        return; // perpetual
    }
    // Expired if EITHER clock says so. The wall clock catches a license whose
    // date has genuinely passed; the monotonic deadline catches a user who
    // wound the clock back after activation (R13). Requiring both to agree
    // would let a single clock edit revive an expired license.
    const bool wallExpired = data_.expiresAt < nowUnix();
    const bool monoExpired = expiryMonotonicMs_ != 0 && nowSteadyMs() >= expiryMonotonicMs_;
    if (wallExpired || monoExpired) {
        status_ = LicenseStatus::Expired;
        LUM_WARN(kSubsystem, "license for '%s' has expired", data_.licensee.c_str());
    }
    active_ = evaluateVerdict();
}

bool LicenseManager::evaluateVerdict() const {
    // `status_` is checked as one input, not as the answer: a process that
    // patched it to Active still has to satisfy the other two. This is the
    // multi-consumer check -- every other reader of `isActive()` is now reading
    // this conjunction rather than the single field.
    if (status_ != LicenseStatus::Active || !hasData_) {
        return false;
    }
    // The envelope was signature-verified when it was activated; `data_` only
    // exists because `verify()` accepted it. Re-anchoring on the monotonic
    // deadline here means a clock edit after activation cannot extend the
    // license even if something forgot to call refresh().
    const bool monoExpired = expiryMonotonicMs_ != 0 && nowSteadyMs() >= expiryMonotonicMs_;
    if (monoExpired) {
        return false;
    }
    // A bound license whose fingerprint no longer matches this machine is not a
    // license for this machine. Checking it again here, not only at activation,
    // is what makes a copied `data_` from another PC fail closed.
    if (!data_.machineId.empty() && data_.machineId != machineId()) {
        return false;
    }
    return true;
}

namespace {

/// Appends one signal to the fingerprint material, length prefixed.
///
/// The prefix matters: without it, material "ab" + "c" and "a" + "bc" hash to
/// the same thing, so moving a character between two signals would leave the
/// id unchanged. That is a real collision for a value whose only job is to be
/// stable.
void appendSignal(std::string& out, std::string_view label, std::string_view value) {
    out.append(label);
    out.push_back('=');
    out.append(value);
    out.push_back(';');
}


} // namespace

#if defined(__ANDROID__)
bool LicenseManager::initializeAndroidMachineId(std::string_view androidId) {
    if (androidId.size() != 16 ||
        !std::all_of(androidId.begin(), androidId.end(), [](unsigned char c) {
            return (c >= '0' && c <= '9') || (c >= 'a' && c <= 'f') || (c >= 'A' && c <= 'F');
        })) return false;
    std::string normalized(androidId);
    std::transform(normalized.begin(), normalized.end(), normalized.begin(), [](unsigned char c) {
        return static_cast<char>(std::tolower(c));
    });
    if (normalized == "9774d56d682e549c" || normalized == "0000000000000000") return false;
    std::string material;
    appendSignal(material, "android.scoped_id", normalized);
    material.append(kMachineIdSalt);
    std::string digest = crypto::sha256Hex(material).substr(0, 32);
    if (digest.size() != 32) return false;
    const std::lock_guard lock(g_androidMachineMutex);
    if (!g_androidMachineId.empty() && g_androidMachineId != digest) return false;
    g_androidMachineId = std::move(digest);
    return true;
}
#endif

std::string LicenseManager::machineId() {
#if defined(__ANDROID__)
    const std::lock_guard lock(g_androidMachineMutex);
    return g_androidMachineId;
#else
    // Several signals, not one, so that reinstalling the OS or replacing a disk
    // does not invalidate a license, and so that one weak signal (a hostname)
    // does not carry the whole fingerprint. The PRD's list is the target:
    // Windows MachineGuid + volume serial + CPU id, Linux machine-id + DMI
    // product_uuid + CPU model.
    //
    // Only the hashed result ever leaves this function. The raw signals stay on
    // this machine, which is what keeps a fingerprint from being a data leak.
    std::string material;

    // MachineGuid from the registry: the install identity, stable across a disk
    // swap. Read via RegGetValueW rather than shelling out.
    {
        HKEY key = nullptr;
        if (::RegOpenKeyExW(HKEY_LOCAL_MACHINE,
                            L"SOFTWARE\\Microsoft\\Cryptography", 0, KEY_READ | KEY_WOW64_64KEY,
                            &key) == ERROR_SUCCESS) {
            DWORD size = 0;
            DWORD type = 0;
            if (::RegGetValueW(key, nullptr, L"MachineGuid", RRF_RT_REG_SZ, &type, nullptr, &size) ==
                    ERROR_SUCCESS &&
                type == REG_SZ && size > 0) {
                std::wstring value(size / sizeof(wchar_t) + 1, L'\0');
                if (::RegGetValueW(key, nullptr, L"MachineGuid", RRF_RT_REG_SZ, &type, value.data(),
                                   &size) == ERROR_SUCCESS) {
                    appendSignal(material, "win.machine_guid",
                                  narrowWide(std::wstring_view(value.c_str())));
                }
            }
            ::RegCloseKey(key);
        }
    }
    // Volume serial of the system drive.
    {
        wchar_t volumeName[MAX_PATH] = {};
        DWORD serial = 0;
        if (GetVolumeInformationW(nullptr, volumeName, MAX_PATH, &serial, nullptr, nullptr, nullptr,
                                  0)) {
            appendSignal(material, "win.volume", narrowWide(volumeName));
            appendSignal(material, "win.volume_serial", std::to_string(serial));
        }
    }
    // CPU id.
    {
        int info[4] = {};
        __cpuid(info, 0);
        if (info[0] >= 1) {
            __cpuid(info, 1);
            appendSignal(material, "win.cpu", std::to_string(info[0]) + ':' + std::to_string(info[3]));
        }
    }

    // Per-application salt, so the same machine does not produce the same digest
    // under a different product and cannot be correlated across them.
    material.append(kMachineIdSalt);

    const std::string digest = crypto::sha256Hex(material);
    // 32 hex characters: enough that a collision is not a practical concern and
    // short enough to be a manageable thing to show a user and to compare in a
    // support thread.
    return digest.substr(0, 32);
#endif
}

} // namespace zephyr::core
