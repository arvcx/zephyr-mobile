#if !defined(ZEPHYR_HEADLESS_LOGIN_PROBE)
#error "Headless login is an explicit test probe and must not bypass the production license gate."
#endif
#include <jni.h>
#include <algorithm>
#include <atomic>
#include <cctype>
#include <cstdint>
#include <chrono>
#include <charconv>
#include <condition_variable>
#include <deque>
#include <memory>
#include <mutex>
#include <string>
#include <thread>
#include <unordered_map>
#include <vector>
#include "Bot/BotConnection.hpp"
#include "Bot/GrowtopiaAuthenticator.hpp"
#include "LicenseUrlValidation.hpp"
#if defined(ZEPHYR_FULL_BOT_PROBE)
#include "FullBotSession.hpp"
#include "Bot/ProxyHealth.hpp"
#include "Bot/Automation/Presets.hpp"
#include "Bot/Automation/AutoGeigerTask.hpp"
#include "Bot/Automation/AutoGhostTask.hpp"
#include "Bot/Automation/AutoCookTask.hpp"
#include "Bot/Automation/LiveDialogTask.hpp"
#include "Bot/Farming/FarmingEngine.hpp"
#include "AndroidSecureStorage.hpp"
#include "ScriptHost.hpp"
#include "Core/EventBus.hpp"
#include "Core/Storage.hpp"
#include "Game/Items/ItemDatabase.hpp"
#include "Game/Text/ColorCodes.hpp"
#include "Game/Render/SpriteAtlas.hpp"
#include "Game/World/WorldScan.hpp"
#include <android/asset_manager.h>
#include <android/asset_manager_jni.h>
#endif
#include "Core/Logger.hpp"
#include "Core/License.hpp"
#include "Core/Version.hpp"
#include "Network/LicenseClient.hpp"
#include "Network/HttpClient.hpp"
#include "Protocol/Crypto.hpp"
#include "Game/Net/GrowtopiaLogin.hpp"

namespace {
using namespace zephyr;
enum class SessionState : int { Connecting = 1, Online = 2, Failed = 3, Stopped = 4 };
std::mutex licenseMutex;
std::mutex licenseNetworkMutex;
core::LicenseManager license;
std::atomic<int> licenseError{0};
std::atomic<int> nextHeartbeatSeconds{300};

// The human-readable half of the last license error (server message/reason),
// kept beside the numeric code so the UI can show what the server actually
// said — desktop shows the refusal message, not just `code 807`.
std::mutex licenseDetailMutex;
std::string licenseErrorDetail;
void setLicenseDetail(std::string detail) {
    std::lock_guard lock(licenseDetailMutex);
    licenseErrorDetail = std::move(detail);
}
std::string licenseDetailText(const core::Error& error) {
    std::string out(error.message());
    const auto reason = error.contextValue("reason");
    if (!reason.empty()) {
        if (!out.empty()) out += ' ';
        out += '('; out += reason; out += ')';
        return out;
    }
    const auto cause = error.contextValue("cause");
    if (!cause.empty()) {
        if (!out.empty()) out += ": ";
        out += cause;
    }
    return out;
}

// The offline-grace clock lives in the Kotlin coordinator, mirroring desktop
// LicenseService: an unreachable server never deactivates the envelope here;
// only a refusal does (and envelope expiry through LicenseManager::refresh).

void eraseSecret(std::string& text) {
    std::fill(text.begin(), text.end(), '\0');
    text.clear();
}

#if !defined(ZEPHYR_FULL_BOT_PROBE)
class LoginSession {
public:
    LoginSession(uint32_t id, bot::ConnectionSettings settings) : connection_(nullptr, id) {
        connection_.applySettings(settings);
        // Server text and error messages can contain credentials; never forward them to logs.
        connection_.setLogSink([](core::LogLevel, const std::string&) {});
        connection_.setGameUpdateHandler([this](const protocol::GameUpdatePacket& update) {
            if (update.packetType() == protocol::packetType::kPingRequest) {
                const uint32_t stamp = connection_.elapsedMs();
                if (stamp != 0) {
                    auto reply = protocol::GameUpdatePacket::pingReply(
                        update.value(), stamp, static_cast<float>(buildRange_) * 32.0f,
                        static_cast<float>(punchRange_) * 32.0f);
                    // shortcut: world state is not loaded by the headless probe; replace
                    // this handler with Bot's complete world-aware handler when ported.
                    static_cast<void>(connection_.sendUpdate(reply));
                }
            } else if (update.packetType() == protocol::packetType::kSetCharacterState) {
                const int build = static_cast<int>(update.jumpCount()) - 126;
                const int punch = static_cast<int>(update.animationType()) - 126;
                if (build > 0) buildRange_ = build;
                if (punch > 0) punchRange_ = punch;
            } else if (update.packetType() == protocol::packetType::kCallFunction) {
                const auto name = update.functionName();
                core::Status result = core::Status::ok();
                if (name == protocol::callFunction::kOnSendToServer)
                    result = connection_.followRedirect(update.objectData());
                else if (name == protocol::callFunction::kLogonAccepted)
                    result = connection_.acknowledgeLogon();
                if (!result.isOk()) {
                    handlerError_.store(static_cast<int>(result.error().code()));
                    wake_.notify_all();
                }
            }
        });
    }
    ~LoginSession() { stop(); eraseSecret(authenticatedToken_); }
    LoginSession(const LoginSession&) = delete;
    LoginSession& operator=(const LoginSession&) = delete;

    void start(bot::BotCredentials credentials) {
        connection_.clearStopRequest();
        worker_ = std::thread([this, credentials = std::move(credentials)]() mutable {
            try {
                const core::Status result = connection_.connect(credentials);
                eraseSecret(credentials.password);
                eraseSecret(credentials.ltoken);
                {
                    std::lock_guard lock(lifecycle_);
                    if (cancelled_.load()) {
                        state_.store(SessionState::Stopped);
                    } else if (!result.isOk()) {
                        error_.store(static_cast<int>(result.error().code()));
                        state_.store(SessionState::Failed);
                    } else {
                        {
                            std::lock_guard tokenLock(tokenMutex_);
                            authenticatedToken_ = connection_.authenticatedLtoken();
                        }
                        connection_.start();
                        state_.store(connection_.connected() ? SessionState::Online : SessionState::Failed);
                    }
                }
                while (!cancelled_.load() && state_.load() == SessionState::Online) {
                    {
                        std::unique_lock lock(waitMutex_);
                        wake_.wait_for(lock, std::chrono::seconds(1), [this] {
                            return cancelled_.load() || handlerError_.load() != 0;
                        });
                        if (cancelled_.load()) break;
                    }
                    bool authorized = false;
                    {
                        std::lock_guard lock(licenseMutex);
                        license.refresh();
                        authorized = license.isActive() && license.hasFeature(core::Feature::SingleBot);
                    }
                    const int handlerError = handlerError_.load();
                    if (!authorized || !connection_.connected() || handlerError != 0) {
                        std::lock_guard lock(lifecycle_);
                        connection_.stop();
                        error_.store(!authorized ? static_cast<int>(core::ErrorCode::LICENSE_NOT_ACTIVATED) :
                                     handlerError != 0 ? handlerError : static_cast<int>(core::ErrorCode::BOT_DISCONNECTED));
                        state_.store(SessionState::Failed);
                        break;
                    }
                }
            } catch (...) {
                eraseSecret(credentials.password);
                eraseSecret(credentials.ltoken);
                error_.store(static_cast<int>(core::ErrorCode::BOT_LOGIN_FAILED));
                state_.store(cancelled_.load() ? SessionState::Stopped : SessionState::Failed);
            }
        });
    }
    // Call off the UI thread: an in-flight network request can take time to stop.
    void stop() {
        std::lock_guard stopLock(stopMutex_);
        cancelled_.store(true);
        wake_.notify_all();
        {
            std::lock_guard lock(lifecycle_);
            connection_.stop();
        }
        if (worker_.joinable()) worker_.join();
        state_.store(SessionState::Stopped);
    }
    int state() const {
        const auto current = state_.load();
        if (current == SessionState::Online && !connection_.connected())
            return static_cast<int>(SessionState::Failed);
        return static_cast<int>(current);
    }
    int error() const { return error_.load(); }
    std::string authenticatedToken() const {
        std::lock_guard lock(tokenMutex_);
        return authenticatedToken_;
    }

private:
    bot::BotConnection connection_;
    std::mutex lifecycle_;
    std::mutex stopMutex_;
    std::mutex waitMutex_;
    std::condition_variable wake_;
    std::atomic<bool> cancelled_{false};
    std::atomic<SessionState> state_{SessionState::Connecting};
    std::atomic<int> error_{0};
    std::atomic<int> handlerError_{0};
    // Only the reactor thread accesses these reach values.
    int buildRange_ = 2;
    int punchRange_ = 2;
    mutable std::mutex tokenMutex_;
    std::string authenticatedToken_;
    std::thread worker_;
};

#else
// Full Bot objects persist after stop, keeping the desktop cooldown/hold for
// subsequent attempts using the same stable client identity.
std::unique_ptr<core::SecureStorage> engineSecrets;
std::unique_ptr<game::ItemDatabase> engineItems;
// One bus for the process. Bots publish through it; the Lua host drains it on
// the thread that steps the bound script.
core::EventBus engineBus;
class LoginSession {
public:
    LoginSession(uint32_t id, bot::BotConfig config)
        : bot_(id, std::move(config), *engineSecrets, [] {
            std::lock_guard lock(licenseMutex);
            license.refresh();
            return license.isActive() && license.hasFeature(core::Feature::SingleBot);
        }, &engineBus, engineItems.get(), [] {
            std::lock_guard lock(licenseMutex);
            license.refresh();
            return license.isActive() && license.hasFeature(core::Feature::Automation);
        }) {}
    bool start() { return bot_.start(); }
    bool updateConfig(bot::BotConfig config) { return bot_.updateConfig(std::move(config)); }
    void stop() { bot_.stop(); }
    int state() const { return static_cast<int>(bot_.state()); }
    int error() const { return bot_.error(); }
    bool requestWarp(std::string_view world) { return bot_.requestWarp(world); }
    bool requestWalkPath(int32_t x, int32_t y) { return bot_.requestWalkPath(x, y); }
    bool requestStopWalk() { return bot_.requestStopWalk(); }
    bool walking() const { return bot_.walking(); }
    bool requestInvAction(int kind, uint16_t itemId, uint32_t count, size_t slot) { return bot_.requestInvAction(kind, itemId, count, slot); }
    int takeInvActionResult() { return bot_.takeInvActionResult(); }
    bool requestTileAction(int kind, int32_t x, int32_t y) { return bot_.requestTileAction(kind, x, y); }
    int takeTileActionResult() { return bot_.takeTileActionResult(); }
    bool requestDialogReply(uint64_t sequence, std::string fields) { return bot_.requestDialogReply(sequence, std::move(fields)); }
    int takeDialogReplyResult() { return bot_.takeDialogReplyResult(); }
    int warpResult() const { return bot_.warpResult(); }
    int botState() const { return static_cast<int>(bot_.botState()); }
    bool requestFarm(bool start, int seedId) { return bot_.requestFarm(start, seedId); }
    int farmStatus() const { return bot_.farmStatus(); }
    int farmError() const { return bot_.farmError(); }
    bool setAutoCollect(bool enabled) { return bot_.setAutoCollect(enabled); }
    bool setCollectOptions(int range, bool gems, bool essences, std::vector<uint16_t> blacklist) { return bot_.setCollectOptions(range, gems, essences, std::move(blacklist)); }
    bool autoCollectActive() const { return bot_.autoCollectActive(); }
    bool autoCollectEnabled() const { return bot_.autoCollectEnabled(); }
    std::string authenticatedToken() const { return bot_.authenticatedLtoken(); }
    /// The Bot a script binds to. The pointer stays valid for the session's
    /// lifetime; ScriptHost::endSession clears the binding when run() exits.
    bot::Bot* bot() { return bot_.bot(); }
    uint32_t botId() const { return bot_.botId(); }
    /// Queues the script on the session worker. 0 means accepted; the load
    /// result is reported through ScriptHost::status.
    int runScript(const std::string& name, const std::string& source) {
        return android::ScriptHost::instance().run(name, source, bot_.bot(), bot_.botId());
    }
private:
    android::FullBotSession bot_;
};
struct StoredBot { std::shared_ptr<LoginSession> session; bot::BotConfig config; };
std::unordered_map<std::string, StoredBot> retainedBots;
#endif

struct Entry { std::string key; std::shared_ptr<LoginSession> session; };
std::mutex sessionsMutex;
std::unordered_map<jlong, Entry> sessions;
std::atomic<uint64_t> nextId{1};

bool fromJava(JNIEnv* env, jstring value, std::string& out) {
    if (value == nullptr) return false;
    const char* chars = env->GetStringUTFChars(value, nullptr);
    if (chars == nullptr) return false;
    out.assign(chars);
    env->ReleaseStringUTFChars(value, chars);
    return true;
}
bool validLicenseUrl(const std::string& url) {
    if (!zephyr::android::validLicenseUrlText(url)) return false;
    try {
        auto parsed = net::parseUrl(url);
        // The desktop client ships http://13.55.183.221 as its default. The
        // mobile client must accept the same URL or every activation of the
        // default server is refused with INVALID_ARGUMENT (902) before a
        // single byte reaches the network.
        if (parsed.hasError()) return false;
        const auto& value = parsed.value();
        return (value.scheme == "https" || value.scheme == "http") &&
               !value.host.empty() && value.port != 0;
    } catch (...) { return false; }
}

std::shared_ptr<LoginSession> lookup(jlong id) {
    std::lock_guard lock(sessionsMutex);
    auto it = sessions.find(id);
    return it == sessions.end() ? nullptr : it->second.session;
}

// ---------------------------------------------------------------------------
// In-app Console ring
// ---------------------------------------------------------------------------
// The desktop Console panel subscribes to the global logger through a
// CallbackLogSink. Android has no ImGui panel, so the same records are buffered
// here and read over JNI by MainActivity. The capacity mirrors the desktop
// default (logging.ui_capacity = 5000) and a full ring drops its oldest half in
// one erase, exactly like ConsolePanel::append.
struct UiLogEntry {
    uint64_t seq = 0;
    core::LogLevel level = core::LogLevel::Info;
    std::string subsystem;
    uint32_t botId = 0;
    std::string botName;
    std::string message;
};

constexpr size_t kUiLogCapacity = 5000;
std::mutex uiLogMutex;
std::deque<UiLogEntry> uiLogRing;
uint64_t uiLogNextSeq = 1;
std::atomic<bool> uiLogReady{false};

std::string sanitizeLogField(const std::string& text) {
    // Two jobs:
    //  1. 0x1F separates fields on the JNI wire, so a record must not be able
    //     to forge a boundary.
    //  2. JNI's NewStringUTF takes *modified* UTF-8: an embedded NUL truncates
    //     the string and a 4-byte sequence (an emoji, which player chat can
    //     carry) is not valid there. Keep valid 1-3 byte sequences and replace
    //     anything else, so a chat line can never take the Console down.
    std::string out;
    out.reserve(text.size());
    for (std::size_t i = 0; i < text.size();) {
        const auto byteAt = [&](std::size_t at) {
            return static_cast<unsigned char>(text[at]);
        };
        const unsigned char first = byteAt(i);
        if (first == 0x00 || first == 0x1f) {
            out.push_back(' ');
            ++i;
            continue;
        }
        if (first < 0x80) {
            out.push_back(static_cast<char>(first));
            ++i;
            continue;
        }
        std::size_t length = 0;
        std::uint32_t codepoint = 0;
        if ((first & 0xE0) == 0xC0) {
            length = 2;
            codepoint = first & 0x1F;
        } else if ((first & 0xF0) == 0xE0) {
            length = 3;
            codepoint = first & 0x0F;
        } else {
            out.push_back('?');
            ++i;
            // A 4-byte lead is followed by continuation bytes; drop them as a
            // unit rather than emitting one '?' per byte.
            while (i < text.size() && (byteAt(i) & 0xC0) == 0x80) ++i;
            continue;
        }
        if (i + length > text.size()) {
            out.push_back('?');
            ++i;
            continue;
        }
        bool valid = true;
        for (std::size_t k = 1; k < length; ++k) {
            const unsigned char next = byteAt(i + k);
            if ((next & 0xC0) != 0x80) {
                valid = false;
                break;
            }
            codepoint = (codepoint << 6) | (next & 0x3F);
        }
        const std::uint32_t minimum = length == 2 ? 0x80u : 0x800u;
        if (!valid || codepoint < minimum || (codepoint >= 0xD800 && codepoint <= 0xDFFF)) {
            out.push_back('?');
            ++i;
            continue;
        }
        out.append(text, i, length);
        i += length;
    }
    return out;
}

void appendUiLog(const core::LogRecord& record) {
    std::lock_guard lock(uiLogMutex);
    if (uiLogRing.size() >= kUiLogCapacity) {
        uiLogRing.erase(uiLogRing.begin(),
                        uiLogRing.begin() + static_cast<std::ptrdiff_t>(uiLogRing.size() / 2));
    }
    UiLogEntry entry;
    entry.seq = uiLogNextSeq++;
    entry.level = record.level;
    entry.subsystem = sanitizeLogField(record.subsystem);
    entry.botId = record.botId;
    entry.botName = sanitizeLogField(record.botName);
    entry.message = sanitizeLogField(record.message);
    uiLogRing.push_back(std::move(entry));
}

// Idempotent. The probe used to call setLevel(Off) on every entry point which
// is why the app had no logs anywhere; the Console is the reason Info is on.
void ensureUiLogging() {
    if (uiLogReady.exchange(true)) return;
    auto& logger = core::Logger::instance();
    logger.addSink(std::make_shared<core::CallbackLogSink>(&appendUiLog));
    logger.start();
    logger.setLevel(core::LogLevel::Info);
}
}

// The ID comes from the Android framework, never from an input supplied by the UI.
extern "C" JNIEXPORT jboolean JNICALL
Java_com_zephyr_mobile_NativeLogin_nativeInitializeMachine(JNIEnv* env, jobject, jobject context) {
    if (!context) return JNI_FALSE;
    ensureUiLogging();
    jclass contextClass = env->GetObjectClass(context);
    if (!contextClass) return JNI_FALSE;
    jmethodID resolverMethod = env->GetMethodID(contextClass, "getContentResolver", "()Landroid/content/ContentResolver;");
    if (!resolverMethod) return JNI_FALSE;
    jobject resolver = env->CallObjectMethod(context, resolverMethod);
    if (env->ExceptionCheck() || !resolver) return JNI_FALSE;
    jclass secure = env->FindClass("android/provider/Settings$Secure");
    if (!secure) return JNI_FALSE;
    jmethodID getString = env->GetStaticMethodID(secure, "getString", "(Landroid/content/ContentResolver;Ljava/lang/String;)Ljava/lang/String;");
    if (!getString) return JNI_FALSE;
    jstring key = env->NewStringUTF("android_id");
    if (!key) return JNI_FALSE;
    auto value = static_cast<jstring>(env->CallStaticObjectMethod(secure, getString, resolver, key));
    env->DeleteLocalRef(key);
    if (env->ExceptionCheck() || !value) return JNI_FALSE;
    std::string id;
    const bool read = fromJava(env, value, id);
    env->DeleteLocalRef(value);
    const bool initialized = read && core::LicenseManager::initializeAndroidMachineId(id);
    eraseSecret(id);
    return initialized ? JNI_TRUE : JNI_FALSE;
}

#if defined(ZEPHYR_FULL_BOT_PROBE)
extern "C" JNIEXPORT jboolean JNICALL
Java_com_zephyr_mobile_NativeLogin_nativeInitializeEngine(JNIEnv* env, jobject, jobject store, jstring jroot, jobject assets) {
    try {
        std::string root;
        if (!store || !assets || !fromJava(env, jroot, root) || root.empty() || root.front() != '/') return JNI_FALSE;
        std::lock_guard lock(sessionsMutex);
        if (engineSecrets) return JNI_TRUE;
        core::Storage storage(root);
        if (!storage.ensureLayout().isOk()) return JNI_FALSE;
        AAssetManager* manager = AAssetManager_fromJava(env, assets);
        if (!manager) return JNI_FALSE;
        AAsset* asset = AAssetManager_open(manager, "items.dat", AASSET_MODE_BUFFER);
        if (!asset) return JNI_FALSE;
        auto database = std::make_unique<game::ItemDatabase>();
        const auto length = AAsset_getLength64(asset);
        const void* bytes = AAsset_getBuffer(asset);
        const bool loaded = bytes && length > 0 && length <= 64 * 1024 * 1024 &&
            database->loadFromBuffer(std::span<const uint8_t>(static_cast<const uint8_t*>(bytes), static_cast<size_t>(length))).isOk();
        AAsset_close(asset);
        if (!loaded) return JNI_FALSE;
        if (!android::initializeSecureStorage(env, store)) return JNI_FALSE;
        engineItems = std::move(database);
        core::Storage::setDefaultRoot(root);
        engineSecrets = std::make_unique<core::SecureStorage>(storage.path("secrets"));
        android::ScriptHost::instance().configure(&engineBus, engineItems.get(), storage.path("scripts"));
        return engineSecrets->available() ? JNI_TRUE : JNI_FALSE;
    } catch (...) { return JNI_FALSE; }
}
extern "C" JNIEXPORT jboolean JNICALL
Java_com_zephyr_mobile_NativeLogin_nativeForgetEngineBot(JNIEnv* env, jobject, jstring jrid) {
    try {
        std::string rid;
        if (!fromJava(env, jrid, rid) || rid.empty() || rid.size() > 256) return JNI_FALSE;
        std::lock_guard lock(sessionsMutex);
        if (!engineSecrets) return JNI_FALSE;
        auto it = retainedBots.find(rid);
        if (it != retainedBots.end()) {
            for (const auto& [unused, active] : sessions)
                if (active.session == it->second.session) return JNI_FALSE;
        }
        if (!engineSecrets->erase("android.bot." + rid).isOk()) return JNI_FALSE;
        // Keep the in-process Bot and its hold even if the vault write fails.
        return JNI_TRUE;
    } catch (...) { return JNI_FALSE; }
}
#endif

// Only the existing RSA-verified license envelope can unlock even this probe.
extern "C" JNIEXPORT jint JNICALL
Java_com_zephyr_mobile_NativeLogin_nativeVerifyEnvelope(JNIEnv* env, jobject, jstring input) {
    std::string envelope;
    if (!fromJava(env, input, envelope)) return -1;
    std::lock_guard lock(licenseMutex);
    if (core::LicenseManager::machineId().empty()) return -1;
    const auto result = license.activate(envelope);
    eraseSecret(envelope);
    return result.isOk() && license.isActive() ? 0 : static_cast<jint>(license.lastError().code());
}

extern "C" JNIEXPORT jboolean JNICALL
Java_com_zephyr_mobile_NativeLogin_nativeLicenseActive(JNIEnv*, jobject) {
    std::lock_guard lock(licenseMutex);
    license.refresh();
    return license.isActive() ? JNI_TRUE : JNI_FALSE;
}

// Network operations are synchronous and must only be called from a worker thread.
extern "C" JNIEXPORT jstring JNICALL
Java_com_zephyr_mobile_NativeLogin_nativeActivateCode(JNIEnv* env, jobject, jstring jcode,
                                                        jstring jurl, jboolean pollApproval) {
    try {
        std::string code, url;
        setLicenseDetail("");
        if (!fromJava(env, jcode, code) || !fromJava(env, jurl, url) || code.empty() ||
            code.size() > 256 || !validLicenseUrl(url)) {
            licenseError.store(static_cast<int>(core::ErrorCode::INVALID_ARGUMENT)); return nullptr;
        }
        const std::string machine = core::LicenseManager::machineId();
        if (machine.empty()) { eraseSecret(code); licenseError.store(static_cast<int>(core::ErrorCode::LICENSE_MACHINE_MISMATCH)); return nullptr; }
        std::lock_guard networkLock(licenseNetworkMutex);
        ensureUiLogging();
        net::HttpClient http; net::LicenseClient client(url, http);
        auto response = client.activate(code, machine, ZEPHYR_VERSION_STRING, 15000, pollApproval);
        eraseSecret(code);
        if (response.hasError()) {
            licenseError.store(static_cast<int>(response.error().code()));
            setLicenseDetail(licenseDetailText(response.error()));
            return nullptr;
        }
        std::lock_guard lock(licenseMutex);
        const auto verified = license.activate(response.value().envelope);
        if (!verified.isOk() || !license.isActive()) {
            licenseError.store(static_cast<int>(license.lastError().code()));
            setLicenseDetail(licenseDetailText(license.lastError()));
            return nullptr;
        }
        licenseError.store(0);
        return env->NewStringUTF(response.value().envelope.c_str());
    } catch (...) { licenseError.store(static_cast<int>(core::ErrorCode::UNKNOWN)); return nullptr; }
}

extern "C" JNIEXPORT jstring JNICALL
Java_com_zephyr_mobile_NativeLogin_nativeHeartbeat(JNIEnv* env, jobject, jstring jcode, jstring jurl) {
    try {
        std::string code, url;
        setLicenseDetail("");
        if (!fromJava(env, jcode, code) || !fromJava(env, jurl, url) || code.empty() ||
            code.size() > 256 || !validLicenseUrl(url)) {
            licenseError.store(static_cast<int>(core::ErrorCode::INVALID_ARGUMENT)); return nullptr;
        }
        const std::string machine = core::LicenseManager::machineId();
        if (machine.empty()) { eraseSecret(code); licenseError.store(static_cast<int>(core::ErrorCode::LICENSE_MACHINE_MISMATCH)); return nullptr; }
        std::lock_guard networkLock(licenseNetworkMutex);
        net::HttpClient http; net::LicenseClient client(url, http);
        auto response = client.heartbeat(code, machine, ZEPHYR_VERSION_STRING, 15000);
        eraseSecret(code);
        std::lock_guard lock(licenseMutex);
        if (response.hasError()) {
            const auto& error = response.error();
            licenseError.store(static_cast<int>(error.code()));
            setLicenseDetail(licenseDetailText(error));
            const bool unreachable = error.code() == core::ErrorCode::LICENSE_SERVER_UNREACHABLE && error.contextValue("reason").empty();
            // Desktop parity (LicenseService::heartbeat): a refusal deactivates;
            // unreachable never does. The coordinator owns the 7-day grace
            // clock and the lock when it runs out.
            if (!unreachable) license.deactivate();
            return nullptr;
        }
        const auto verified = license.activate(response.value().envelope);
        if (!verified.isOk() || !license.isActive()) {
            licenseError.store(static_cast<int>(license.lastError().code()));
            setLicenseDetail(licenseDetailText(license.lastError()));
            return nullptr;
        }
        nextHeartbeatSeconds.store(static_cast<int>(std::clamp(response.value().nextInSeconds, 1u, 86400u)));
        licenseError.store(0);
        return env->NewStringUTF(response.value().envelope.c_str());
    } catch (...) { licenseError.store(static_cast<int>(core::ErrorCode::UNKNOWN)); return nullptr; }
}

extern "C" JNIEXPORT jint JNICALL
Java_com_zephyr_mobile_NativeLogin_nativeLicenseError(JNIEnv*, jobject) { return licenseError.load(); }
extern "C" JNIEXPORT jstring JNICALL
Java_com_zephyr_mobile_NativeLogin_nativeLicenseErrorDetail(JNIEnv* env, jobject) {
    std::lock_guard lock(licenseDetailMutex);
    return licenseErrorDetail.empty() ? nullptr : env->NewStringUTF(licenseErrorDetail.c_str());
}
extern "C" JNIEXPORT jint JNICALL
Java_com_zephyr_mobile_NativeLogin_nativeNextHeartbeatSeconds(JNIEnv*, jobject) { return nextHeartbeatSeconds.load(); }
extern "C" JNIEXPORT void JNICALL
Java_com_zephyr_mobile_NativeLogin_nativeForgetLicense(JNIEnv*, jobject) {
    std::lock_guard lock(licenseMutex);
    license.deactivate(); licenseError.store(0); setLicenseDetail("");
}

// ---- In-app Console --------------------------------------------------------
// Each line is "seq\x1Flevel\x1Fsubsystem\x1FbotId\x1FbotName\x1Fmessage".
// The level is the numeric zephyr::core::LogLevel so the UI can colour it.
extern "C" JNIEXPORT jobjectArray JNICALL
Java_com_zephyr_mobile_NativeLogin_nativeLogs(JNIEnv* env, jobject, jlong sinceSeq) {
    try {
        ensureUiLogging();
        std::vector<UiLogEntry> pending;
        {
            std::lock_guard lock(uiLogMutex);
            for (const auto& entry : uiLogRing) {
                if (static_cast<jlong>(entry.seq) > sinceSeq) pending.push_back(entry);
            }
        }
        jclass type = env->FindClass("java/lang/String");
        if (!type) return nullptr;
        jobjectArray out = env->NewObjectArray(static_cast<jsize>(pending.size()), type, nullptr);
        if (!out) return nullptr;
        for (jsize i = 0; i < static_cast<jsize>(pending.size()); ++i) {
            const auto& entry = pending[static_cast<size_t>(i)];
            std::string line = std::to_string(entry.seq);
            line += '\x1f';
            line += std::to_string(static_cast<int>(entry.level));
            line += '\x1f';
            line += entry.subsystem;
            line += '\x1f';
            line += std::to_string(entry.botId);
            line += '\x1f';
            line += entry.botName;
            line += '\x1f';
            line += entry.message;
            jstring value = env->NewStringUTF(line.c_str());
            if (!value) return nullptr;
            env->SetObjectArrayElement(out, i, value);
            env->DeleteLocalRef(value);
        }
        return out;
    } catch (...) { return nullptr; }
}

extern "C" JNIEXPORT jint JNICALL
Java_com_zephyr_mobile_NativeLogin_nativeLogPending(JNIEnv*, jobject, jlong sinceSeq) {
    try {
        ensureUiLogging();
        std::lock_guard lock(uiLogMutex);
        jint count = 0;
        for (const auto& entry : uiLogRing) {
            if (static_cast<jlong>(entry.seq) > sinceSeq) ++count;
        }
        return count;
    } catch (...) { return 0; }
}

extern "C" JNIEXPORT void JNICALL
Java_com_zephyr_mobile_NativeLogin_nativeClearLogs(JNIEnv*, jobject) {
    try {
        std::lock_guard lock(uiLogMutex);
        uiLogRing.clear();
    } catch (...) {}
}

extern "C" JNIEXPORT jlong JNICALL
Java_com_zephyr_mobile_NativeLogin_nativeLogSeq(JNIEnv*, jobject) {
    try {
        std::lock_guard lock(uiLogMutex);
        return uiLogNextSeq > 0 ? static_cast<jlong>(uiLogNextSeq - 1) : 0;
    } catch (...) { return 0; }
}

extern "C" JNIEXPORT void JNICALL
Java_com_zephyr_mobile_NativeLogin_nativeClearLogsForBot(JNIEnv*, jobject, jint botId) {
    try {
        // ConsolePanel::Clear with a bot filter erases that bot's records and
        // nobody else's; leaving them in the native ring would resurrect them
        // the moment a paused view resumes.
        const auto id = static_cast<uint32_t>(botId);
        std::lock_guard lock(uiLogMutex);
        uiLogRing.erase(std::remove_if(uiLogRing.begin(), uiLogRing.end(),
                                       [id](const UiLogEntry& entry) { return entry.botId == id; }),
                        uiLogRing.end());
    } catch (...) {}
}

extern "C" JNIEXPORT jobjectArray JNICALL
Java_com_zephyr_mobile_NativeLogin_nativeNewIdentity(JNIEnv* env, jobject) {
    try {
        jclass type = env->FindClass("java/lang/String");
        if (!type) return nullptr;
        jobjectArray out = env->NewObjectArray(3, type, nullptr);
        if (!out) return nullptr;
        const std::string values[] = {game::generateRid(), game::randomMac(), game::randomHex(32)};
        for (jsize i = 0; i < 3; ++i) {
            jstring value = env->NewStringUTF(values[i].c_str());
            if (!value) return nullptr;
            env->SetObjectArrayElement(out, i, value);
            env->DeleteLocalRef(value);
        }
        return out;
    } catch (...) { return nullptr; }
}

extern "C" JNIEXPORT jlong JNICALL
Java_com_zephyr_mobile_NativeLogin_nativeStart(JNIEnv* env, jobject, jstring jname, jstring jsecret,
    jboolean tokenOnly, jstring jproxyHost, jint proxyPort, jstring jproxyUser, jstring jproxyPassword,
    jstring jrid, jstring jmac, jstring jwk, jstring jserverOverride) {
    try {
        std::string name, secret, host, user, password, rid, mac, wk, serverOverride;
        if (!fromJava(env, jname, name) || !fromJava(env, jsecret, secret) ||
            !fromJava(env, jproxyHost, host) || !fromJava(env, jproxyUser, user) ||
            !fromJava(env, jproxyPassword, password) || !fromJava(env, jrid, rid) ||
            !fromJava(env, jmac, mac) || !fromJava(env, jwk, wk) ||
            !fromJava(env, jserverOverride, serverOverride)) return 0;
        if (name.empty() || secret.empty() || rid.empty() || mac.empty() || wk.empty() ||
            user.size() > 255 || password.size() > 255 || serverOverride.size() > 253 ||
            std::any_of(serverOverride.begin(), serverOverride.end(),
                        [](unsigned char c) { return std::isspace(c) != 0 || c == '/'; }) ||
            (!host.empty() && (proxyPort <= 0 || proxyPort > 65535)) ||
            (host.empty() && (proxyPort != 0 || !user.empty() || !password.empty()))) return 0;
        std::string key = name;
        std::transform(key.begin(), key.end(), key.begin(), [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
#if defined(ZEPHYR_FULL_BOT_PROBE)
        ensureUiLogging();
        std::lock_guard lock(sessionsMutex);
        if (!engineSecrets || !engineSecrets->available()) return 0;
        {
            std::lock_guard licenseLock(licenseMutex);
            license.refresh();
            if (!license.isActive() || !license.hasFeature(core::Feature::SingleBot) ||
                !license.allowsBotCount(sessions.size() + 1)) return 0;
        }
        for (const auto& [unused, entry] : sessions) if (entry.key == key) return 0;
        bot::BotConfig config;
        config.name = name;
        config.username = name;
        config.clientRid = rid; config.clientMac = mac; config.clientWk = wk;
        config.autoReconnect = false;
        config.proxyHost = host; config.proxyPort = static_cast<uint16_t>(proxyPort);
        config.proxyUser = user; config.proxyPassword = password;
        config.serverOverride = serverOverride;
        const std::string credentialKey = "android.bot." + rid;
        auto old = retainedBots.find(rid);
        if (old != retainedBots.end()) {
            for (const auto& [unused, active] : sessions)
                if (active.session == old->second.session) return 0;
        }
        if (tokenOnly) config.ltokenKey = credentialKey;
        else config.credentialKey = credentialKey;
        auto previous = engineSecrets->load(credentialKey);
        // A missing secret after deletion may mean the vault write failed. Keep
        // any retained Bot hold rather than treating absence as a credential edit.
        bool changedSecret = previous.hasError() && old == retainedBots.end();
        if (!previous.hasError()) {
            const auto& old = previous.value();
            // Desktop writes the refreshed bare token; the vault stores its
            // equivalent packed token with the stable identity appended.
            changedSecret = old != secret && !(tokenOnly && secret.size() > old.size() &&
                secret.compare(0, old.size(), old) == 0 && secret[old.size()] == '|');
        }
        if (!engineSecrets->store(credentialKey, secret).isOk()) { eraseSecret(secret); return 0; }
        eraseSecret(secret);
        const uint64_t rawId = nextId.fetch_add(1);
        if (rawId == 0 || rawId > UINT32_MAX) return 0;
        std::shared_ptr<LoginSession> session;
        if (old == retainedBots.end()) {
            session = std::make_shared<LoginSession>(static_cast<uint32_t>(rawId), config);
            retainedBots.emplace(rid, StoredBot{session, config});
        } else {
            const auto& was = old->second.config;
            const bool changed = was.name != config.name || was.username != config.username ||
                was.clientMac != config.clientMac || was.clientWk != config.clientWk ||
                was.proxyHost != config.proxyHost || was.proxyPort != config.proxyPort ||
                was.proxyUser != config.proxyUser || was.proxyPassword != config.proxyPassword ||
                was.serverOverride != config.serverOverride ||
                was.ltokenKey != config.ltokenKey || was.credentialKey != config.credentialKey;
            session = old->second.session;
            if ((changed || changedSecret) && !session->updateConfig(config)) return 0;
            if (changed || changedSecret) old->second.config = config;
        }
        const jlong id = static_cast<jlong>(rawId);
        sessions.emplace(id, Entry{std::move(key), session});
        if (!session->start()) { sessions.erase(id); return 0; }
        return id;
#else
        bot::ConnectionSettings settings;
        settings.autoReconnect = false;
        if (!host.empty()) {
            settings.useSocks5 = true;
            settings.socks5.host = std::move(host);
            settings.socks5.port = static_cast<uint16_t>(proxyPort);
            settings.socks5.username = std::move(user);
            settings.socks5.password = std::move(password);
        }
        bot::BotCredentials credentials;
        credentials.username = std::move(name);
        if (tokenOnly) { credentials.kind = bot::BotCredentials::Kind::Ltoken; credentials.ltoken = std::move(secret); }
        else { credentials.kind = bot::BotCredentials::Kind::Credentials; credentials.password = std::move(secret); }
        credentials.rid = std::move(rid); credentials.mac = std::move(mac); credentials.wk = std::move(wk);
        credentials.serverOverride = std::move(serverOverride);
        // The Console reads the shared logger, so bot login must publish there.
        ensureUiLogging();
        std::lock_guard lock(sessionsMutex);
        {
            std::lock_guard licenseLock(licenseMutex);
            license.refresh();
            if (!license.isActive() || !license.hasFeature(core::Feature::SingleBot) ||
                !license.allowsBotCount(sessions.size() + 1)) return 0;
        }
        for (const auto& [unused, entry] : sessions) if (entry.key == key) return 0;
        const uint64_t rawId = nextId.fetch_add(1);
        if (rawId == 0 || rawId > UINT32_MAX) return 0;
        const jlong id = static_cast<jlong>(rawId);
        auto session = std::make_shared<LoginSession>(static_cast<uint32_t>(rawId), std::move(settings));
        sessions.emplace(id, Entry{std::move(key), session});
        try { session->start(std::move(credentials)); }
        catch (...) { sessions.erase(id); return 0; }
        return id;
#endif
    } catch (...) { return 0; }
}

#if defined(ZEPHYR_FULL_BOT_PROBE)
extern "C" JNIEXPORT jboolean JNICALL
Java_com_zephyr_mobile_NativeLogin_nativeRequestFarm(JNIEnv*, jobject, jlong id, jboolean start, jint seedId) {
    try { auto session = lookup(id); return session && session->requestFarm(start, seedId) ? JNI_TRUE : JNI_FALSE; }
    catch (...) { return JNI_FALSE; }
}
extern "C" JNIEXPORT jint JNICALL
Java_com_zephyr_mobile_NativeLogin_nativeFarmStatus(JNIEnv*, jobject, jlong id) {
    auto session = lookup(id); return session ? session->farmStatus() : 0;
}
extern "C" JNIEXPORT jint JNICALL
Java_com_zephyr_mobile_NativeLogin_nativeFarmError(JNIEnv*, jobject, jlong id) {
    auto session = lookup(id); return session ? session->farmError() : 0;
}
extern "C" JNIEXPORT jobjectArray JNICALL
Java_com_zephyr_mobile_NativeLogin_nativeSearchItems(JNIEnv* env, jobject, jstring jquery) {
    try {
        std::string query;
        if (!fromJava(env, jquery, query) || query.empty() || query.size() > 128) return nullptr;
        {
            std::lock_guard lock(licenseMutex);
            license.refresh();
            if (!license.isActive() || !license.hasFeature(core::Feature::ItemDatabase)) return nullptr;
        }
        game::ItemDatabase* items = nullptr;
        { std::lock_guard lock(sessionsMutex); items = engineItems.get(); }
        if (!items) return nullptr;
        std::vector<uint32_t> ids;
        uint32_t number = 0;
        const auto parsed = std::from_chars(query.data(), query.data() + query.size(), number);
        if (parsed.ec == std::errc{} && parsed.ptr == query.data() + query.size()) {
            if (items->find(number)) ids.push_back(number);
        } else ids = items->search(query, game::ItemCategory::Unknown, 50);
        jclass stringClass = env->FindClass("java/lang/String");
        if (!stringClass) return nullptr;
        jobjectArray result = env->NewObjectArray(static_cast<jsize>(ids.size()), stringClass, nullptr);
        env->DeleteLocalRef(stringClass);
        if (!result) return nullptr;
        for (jsize i = 0; i < static_cast<jsize>(ids.size()); ++i) {
            const auto* item = items->find(ids[static_cast<size_t>(i)]);
            if (!item) return nullptr;
            const std::string row = std::to_string(item->id) + "\t" + (item->isSeedItem() ? "1" : "0") + "\t" + item->name;
            jstring value = env->NewStringUTF(row.c_str());
            if (!value) return nullptr;
            env->SetObjectArrayElement(result, i, value);
            env->DeleteLocalRef(value);
            if (env->ExceptionCheck()) return nullptr;
        }
        return result;
    } catch (...) { return nullptr; }
}

// Explicit, on-demand check: SOCKS authentication and UDP ASSOCIATE only.
// It does not open a game session or forward credentials to logs.
extern "C" JNIEXPORT jint JNICALL
Java_com_zephyr_mobile_NativeLogin_nativeTestProxy(JNIEnv* env, jobject, jstring jhost, jint port, jstring juser, jstring jpassword) {
    try {
        std::string host, user, password;
        if (!fromJava(env, jhost, host) || !fromJava(env, juser, user) || !fromJava(env, jpassword, password) ||
            host.empty() || host.size() > 253 || port < 1 || port > 65535 || user.size() > 255 || password.size() > 255)
            return 0;
        ensureUiLogging();
        bot::ProxyEntry entry; entry.host = std::move(host); entry.port = static_cast<uint16_t>(port); entry.user = std::move(user);
        const auto outcome = bot::checkProxyFast(entry, password);
        eraseSecret(password);
        return outcome.udpOk ? 1 : outcome.tcpOk ? 2 : 3;
    } catch (...) { return 0; }
}
extern "C" JNIEXPORT jboolean JNICALL
Java_com_zephyr_mobile_NativeLogin_nativeSetCollectOptions(JNIEnv* env, jobject, jlong id, jint range, jboolean gems, jboolean essences, jintArray ids) {
    try {
        auto session = lookup(id);
        if (!session || !ids) return JNI_FALSE;
        const jsize count = env->GetArrayLength(ids);
        if (count < 0 || count > 256 || env->ExceptionCheck()) return JNI_FALSE;
        std::vector<jint> input(static_cast<size_t>(count));
        if (count) env->GetIntArrayRegion(ids, 0, count, input.data());
        if (env->ExceptionCheck()) return JNI_FALSE;
        std::vector<uint16_t> blacklist; blacklist.reserve(input.size());
        for (jint item : input) { if (item < 1 || item > 65535) return JNI_FALSE; blacklist.push_back(static_cast<uint16_t>(item)); }
        return session->setCollectOptions(range, gems, essences, std::move(blacklist)) ? JNI_TRUE : JNI_FALSE;
    } catch (...) { return JNI_FALSE; }
}
extern "C" JNIEXPORT jboolean JNICALL
Java_com_zephyr_mobile_NativeLogin_nativeSetAutoCollect(JNIEnv*, jobject, jlong id, jboolean enabled) {
    try { auto session = lookup(id); return session && session->setAutoCollect(enabled) ? JNI_TRUE : JNI_FALSE; }
    catch (...) { return JNI_FALSE; }
}
extern "C" JNIEXPORT jboolean JNICALL
Java_com_zephyr_mobile_NativeLogin_nativeAutoCollectEnabled(JNIEnv*, jobject, jlong id) {
    auto session = lookup(id);
    return session && session->autoCollectEnabled() ? JNI_TRUE : JNI_FALSE;
}
extern "C" JNIEXPORT jboolean JNICALL
Java_com_zephyr_mobile_NativeLogin_nativeAutoCollectActive(JNIEnv*, jobject, jlong id) {
    auto session = lookup(id);
    return session && session->autoCollectActive() ? JNI_TRUE : JNI_FALSE;
}
extern "C" JNIEXPORT jboolean JNICALL
Java_com_zephyr_mobile_NativeLogin_nativeRequestWarp(JNIEnv* env, jobject, jlong id, jstring input) {
    try {
        std::string world;
        auto session = lookup(id);
        return session && fromJava(env, input, world) && session->requestWarp(world) ? JNI_TRUE : JNI_FALSE;
    } catch (...) { return JNI_FALSE; }
}
extern "C" JNIEXPORT jint JNICALL
Java_com_zephyr_mobile_NativeLogin_nativeBotState(JNIEnv*, jobject, jlong id) {
    auto session = lookup(id);
    return session ? session->botState() : -1;
}
extern "C" JNIEXPORT jint JNICALL
Java_com_zephyr_mobile_NativeLogin_nativeWarpResult(JNIEnv*, jobject, jlong id) {
    auto session = lookup(id);
    return session ? session->warpResult() : 0;
}

// ---------------------------------------------------------------------------
// Automation configuration + preset runs (desktop parity). These mutate the
// live BotConfig exactly like the desktop UI does; the engine ticks them
// (tickAutoBuyPack, PlaceBreakTask via the preset queue).
// ---------------------------------------------------------------------------
extern "C" JNIEXPORT jboolean JNICALL
Java_com_zephyr_mobile_NativeLogin_nativeSetAutoBuyPack(JNIEnv* env, jobject, jlong id,
    jboolean enabled, jint gemsLimit, jstring jstorage, jint packIndex) {
    try {
        auto session = lookup(id);
        if (!session) return JNI_FALSE;
        if (packIndex < 0 || packIndex >= static_cast<jint>(bot::BotConfig::AutoBuyPackSettings::kPacks.size()))
            return JNI_FALSE;
        bot::BotConfig::AutoBuyPackSettings settings;
        settings.pack = bot::BotConfig::AutoBuyPackSettings::kPacks[static_cast<size_t>(packIndex)].pack;
        std::string storage;
        if (!fromJava(env, jstorage, storage)) return JNI_FALSE;
        if (gemsLimit < settings.selectedPack().price) return JNI_FALSE;
        if (!bot::BotConfig::AutoBuyPackSettings::validStorageWorld(storage)) return JNI_FALSE;
        auto* bot = session->bot();
        if (!bot) return JNI_FALSE;
        auto config = bot->configSnapshot();
        config.autoBuyPack.enabled = enabled;
        config.autoBuyPack.pack = settings.pack;
        config.autoBuyPack.gemsLimit = gemsLimit;
        config.autoBuyPack.storageWorld = std::move(storage);
        bot->updateConfig(std::move(config));
        return JNI_TRUE;
    } catch (...) { return JNI_FALSE; }
}
extern "C" JNIEXPORT jboolean JNICALL
Java_com_zephyr_mobile_NativeLogin_nativeSetPlaceBreak(JNIEnv*, jobject, jlong id,
    jint blockId, jint mask, jboolean punchEnabled, jboolean placeEnabled, jint punchDelayMs, jint placeDelayMs) {
    try {
        auto session = lookup(id);
        if (!session) return JNI_FALSE;
        if (!punchEnabled && !placeEnabled) return JNI_FALSE;
        if (blockId < 0 || blockId > 65535) return JNI_FALSE;
        const auto bits = static_cast<uint32_t>(mask);
        if (mask < 0 || bits == 0 || (bits & ~bot::BotConfig::kPlaceBreakMaskBits) != 0) return JNI_FALSE;
        auto* bot = session->bot();
        if (!bot) return JNI_FALSE;
        auto config = bot->configSnapshot();
        config.placeBreakItem = static_cast<uint16_t>(blockId);
        config.placeBreakMask = bits;
        config.placeBreakPunch = punchEnabled;
        config.placeBreakPlace = placeEnabled;
        bot->updateConfig(std::move(config));
        bot->setPlaceBreakDelays(static_cast<uint32_t>(punchDelayMs), static_cast<uint32_t>(placeDelayMs));
        return JNI_TRUE;
    } catch (...) { return JNI_FALSE; }
}
extern "C" JNIEXPORT jboolean JNICALL
Java_com_zephyr_mobile_NativeLogin_nativeRunPreset(JNIEnv* env, jobject, jlong id, jstring jname) {
    try {
        std::string name;
        auto session = lookup(id);
        if (!session || !fromJava(env, jname, name) || name.empty()) return JNI_FALSE;
        {
            std::lock_guard lock(licenseMutex);
            license.refresh();
            if (!license.isActive() || !license.hasFeature(core::Feature::Automation)) return JNI_FALSE;
        }
        auto* bot = session->bot();
        if (!bot) return JNI_FALSE;
        auto* manager = bot->automation();
        if (!manager || !manager->idle()) return JNI_FALSE;
        const auto built = bot::PresetLibrary::build(name, *bot);
        if (built.hasError() || built.value().empty()) return JNI_FALSE;
        return manager->enqueue(built.value().front(), 1).isOk() ? JNI_TRUE : JNI_FALSE;
    } catch (...) { return JNI_FALSE; }
}
extern "C" JNIEXPORT jboolean JNICALL
Java_com_zephyr_mobile_NativeLogin_nativeStopPreset(JNIEnv* env, jobject, jlong id, jstring jname) {
    try {
        std::string name;
        auto session = lookup(id);
        if (!session || !fromJava(env, jname, name)) return JNI_FALSE;
        auto* bot = session->bot();
        auto* manager = bot ? bot->automation() : nullptr;
        return manager && manager->cancelTaskNamed(name).isOk() ? JNI_TRUE : JNI_FALSE;
    } catch (...) { return JNI_FALSE; }
}
extern "C" JNIEXPORT jint JNICALL
Java_com_zephyr_mobile_NativeLogin_nativePresetRunning(JNIEnv* env, jobject, jlong id, jstring jname) {
    try {
        std::string name;
        auto session = lookup(id);
        if (!session || !fromJava(env, jname, name)) return 0;
        auto* bot = session->bot();
        auto* manager = bot ? bot->automation() : nullptr;
        return manager && manager->hasTaskNamed(name) ? 1 : 0;
    } catch (...) { return 0; }
}

// ---------------------------------------------------------------------------
// Remaining automation config (desktop BotConfig groups) + direct starters
// for the tasks that are not presets. Setters mutate the live BotConfig the
// same way the desktop cards do; starters enqueue one task when idle.
// ---------------------------------------------------------------------------
namespace {
bot::Bot* jniBot(jlong id) {
    auto session = lookup(id);
    return session ? session->bot() : nullptr;
}
bool jniAutomationReady(bot::Bot* bot) {
    if (!bot) return false;
    {
        std::lock_guard lock(licenseMutex);
        license.refresh();
        if (!license.isActive() || !license.hasFeature(core::Feature::Automation)) return false;
    }
    auto* manager = bot->automation();
    return manager && manager->idle();
}
bool jniEnqueue(bot::Bot* bot, bot::TaskPtr task) {
    auto* manager = bot ? bot->automation() : nullptr;
    return manager && manager->enqueue(std::move(task), 1).isOk();
}
bool jniString(JNIEnv* env, jstring value, std::string& out) { return fromJava(env, value, out); }
bool jniStrings(JNIEnv* env, jobjectArray values, std::vector<std::string>& out) {
    if (!values) return false;
    const jsize count = env->GetArrayLength(values);
    if (count < 0 || count > 512 || env->ExceptionCheck()) return false;
    out.clear();
    for (jsize i = 0; i < count; ++i) {
        auto item = static_cast<jstring>(env->GetObjectArrayElement(values, i));
        if (!item || env->ExceptionCheck()) return false;
        std::string text;
        const bool ok = fromJava(env, item, text);
        env->DeleteLocalRef(item);
        if (!ok) return false;
        out.push_back(std::move(text));
    }
    return true;
}
} // namespace

extern "C" JNIEXPORT jboolean JNICALL
Java_com_zephyr_mobile_NativeLogin_nativeSetAutoWear(JNIEnv* env, jobject, jlong id,
    jboolean enabled, jint itemId, jstring jstorage) {
    try {
        auto* bot = jniBot(id);
        std::string storage;
        if (!bot || itemId < 0 || itemId > 65535 || !jniString(env, jstorage, storage)) return JNI_FALSE;
        if (enabled && !bot::BotConfig::AutoWearSettings::validStorageWorld(storage)) return JNI_FALSE;
        auto config = bot->configSnapshot();
        config.autoWear.enabled = enabled;
        config.autoWear.itemId = static_cast<uint32_t>(itemId);
        config.autoWear.storageWorld = std::move(storage);
        bot->updateConfig(std::move(config));
        return JNI_TRUE;
    } catch (...) { return JNI_FALSE; }
}
extern "C" JNIEXPORT jboolean JNICALL
Java_com_zephyr_mobile_NativeLogin_nativeSetGeiger(JNIEnv* env, jobject, jlong id,
    jstring jhunt, jstring jpickup, jstring jloot, jstring jlootIds, jint rechargeMin) {
    try {
        auto* bot = jniBot(id);
        bot::BotConfig::AutoGeigerSettings settings;
        if (!bot || !jniString(env, jhunt, settings.huntWorld) || !jniString(env, jpickup, settings.pickupWorld) ||
            !jniString(env, jloot, settings.lootWorld) || !jniString(env, jlootIds, settings.lootItemIds)) return JNI_FALSE;
        settings.rechargeMinutes = rechargeMin;
        if (!bot::AutoGeigerTask::validate(settings).isOk()) return JNI_FALSE;
        auto config = bot->configSnapshot();
        config.autoGeiger = std::move(settings);
        bot->updateConfig(std::move(config));
        return JNI_TRUE;
    } catch (...) { return JNI_FALSE; }
}
extern "C" JNIEXPORT jboolean JNICALL
Java_com_zephyr_mobile_NativeLogin_nativeSetGhost(JNIEnv* env, jobject, jlong id,
    jstring jworld, jint targetCount, jint maxMisses, jint shotMs, jint idleSec,
    jstring jpickup, jstring jstorage) {
    try {
        auto* bot = jniBot(id);
        bot::BotConfig::AutoGhostSettings settings;
        if (!bot || !jniString(env, jworld, settings.world) ||
            !jniString(env, jpickup, settings.pickupWorld) || !jniString(env, jstorage, settings.storageWorld)) return JNI_FALSE;
        settings.targetCount = targetCount;
        settings.maxMisses = maxMisses;
        settings.shotIntervalMs = shotMs;
        settings.idleTimeoutSeconds = idleSec;
        if (!bot::AutoGhostTask::validate(settings).isOk()) return JNI_FALSE;
        auto config = bot->configSnapshot();
        config.autoGhost = std::move(settings);
        bot->updateConfig(std::move(config));
        return JNI_TRUE;
    } catch (...) { return JNI_FALSE; }
}
extern "C" JNIEXPORT jboolean JNICALL
Java_com_zephyr_mobile_NativeLogin_nativeSetFactory(JNIEnv* env, jobject, jlong id,
    jstring jworld, jstring jstorage, jint seed, jint left, jint right, jint floorY,
    jint breakX, jint breakY, jint grinderX, jint grinderY, jint dropX, jint dropY, jint threshold) {
    try {
        auto* bot = jniBot(id);
        bot::FactoryPlan plan;
        if (!bot || seed < 0 || seed > 65535 || !jniString(env, jworld, plan.world) ||
            !jniString(env, jstorage, plan.storage)) return JNI_FALSE;
        plan.seed = static_cast<uint16_t>(seed);
        plan.left = left; plan.right = right; plan.floorY = floorY;
        plan.breakX = breakX; plan.breakY = breakY;
        plan.grinderX = grinderX; plan.grinderY = grinderY;
        plan.dropX = dropX; plan.dropY = dropY;
        plan.threshold = static_cast<uint32_t>(threshold);
        if (!bot::FactoryTask(plan).validate(*bot).isOk()) return JNI_FALSE;
        auto config = bot->configSnapshot();
        config.factory = std::move(plan);
        bot->updateConfig(std::move(config));
        return JNI_TRUE;
    } catch (...) { return JNI_FALSE; }
}
extern "C" JNIEXPORT jboolean JNICALL
Java_com_zephyr_mobile_NativeLogin_nativeSetCooking(JNIEnv* env, jobject, jlong id,
    jstring jrecipe, jstring jworld, jintArray jovens, jint heat, jboolean seasoning,
    jboolean repeat, jint maxCycles, jstring jstorage, jint cookX, jint cookY, jstring joutput) {
    try {
        auto* bot = jniBot(id);
        if (!bot || !jovens) return JNI_FALSE;
        bot::BotConfig::CookingSettings settings;
        if (!jniString(env, jrecipe, settings.recipe) || !jniString(env, jworld, settings.world) ||
            !jniString(env, jstorage, settings.storageWorld) || !jniString(env, joutput, settings.outputWorld)) return JNI_FALSE;
        const jsize count = env->GetArrayLength(jovens);
        if (count < 0 || count % 2 != 0 || count / 2 > static_cast<jsize>(bot::BotConfig::CookingSettings::kMaxOvens) ||
            env->ExceptionCheck()) return JNI_FALSE;
        std::vector<jint> coords(static_cast<size_t>(count));
        if (count) env->GetIntArrayRegion(jovens, 0, count, coords.data());
        if (env->ExceptionCheck()) return JNI_FALSE;
        for (jsize i = 0; i + 1 < count; i += 2) settings.ovens.emplace_back(coords[i], coords[i + 1]);
        settings.heat = heat;
        settings.seasoning = seasoning;
        settings.repeat = repeat;
        settings.maxCycles = static_cast<uint32_t>(maxCycles);
        settings.cookX = cookX;
        settings.cookY = cookY;
        auto config = bot->configSnapshot();
        config.cooking = std::move(settings);
        bot->updateConfig(std::move(config));
        return JNI_TRUE;
    } catch (...) { return JNI_FALSE; }
}
extern "C" JNIEXPORT jboolean JNICALL
Java_com_zephyr_mobile_NativeLogin_nativeSetMalady(JNIEnv* env, jobject, jlong id,
    jint target, jstring jworld, jstring jchat, jint x, jint y, jint otherX, jint otherY) {
    try {
        auto* bot = jniBot(id);
        bot::BotConfig::MaladySettings settings;
        if (!bot || !jniString(env, jworld, settings.world) || !jniString(env, jchat, settings.chat)) return JNI_FALSE;
        settings.target = target;
        settings.x = x; settings.y = y;
        settings.otherX = otherX; settings.otherY = otherY;
        auto config = bot->configSnapshot();
        config.malady = std::move(settings);
        bot->updateConfig(std::move(config));
        return JNI_TRUE;
    } catch (...) { return JNI_FALSE; }
}
extern "C" JNIEXPORT jboolean JNICALL
Java_com_zephyr_mobile_NativeLogin_nativeSetAutoFish(JNIEnv* env, jobject, jlong id,
    jint bait, jint rod, jint tileX, jint tileY, jint keep, jstring jstorage, jint standX, jint standY) {
    try {
        auto* bot = jniBot(id);
        bot::BotConfig::AutoFishSettings settings;
        if (!bot || bait < 0 || bait > 65535 || rod < 0 || rod > 65535 || keep < 0 || keep > 65535 ||
            !jniString(env, jstorage, settings.storageWorld)) return JNI_FALSE;
        settings.baitItem = static_cast<uint16_t>(bait);
        settings.fishingRodItem = static_cast<uint16_t>(rod);
        settings.tileX = tileX; settings.tileY = tileY;
        settings.keepItem = static_cast<uint16_t>(keep);
        settings.standX = standX; settings.standY = standY;
        bot->setAutoFishSettings(settings);
        return JNI_TRUE;
    } catch (...) { return JNI_FALSE; }
}
extern "C" JNIEXPORT jboolean JNICALL
Java_com_zephyr_mobile_NativeLogin_nativeSetRotationWorlds(JNIEnv* env, jobject, jlong id, jobjectArray jworlds) {
    try {
        auto* bot = jniBot(id);
        std::vector<std::string> worlds;
        if (!bot || !jniStrings(env, jworlds, worlds)) return JNI_FALSE;
        bot->setRotationWorlds(worlds);
        return JNI_TRUE;
    } catch (...) { return JNI_FALSE; }
}
extern "C" JNIEXPORT jboolean JNICALL
Java_com_zephyr_mobile_NativeLogin_nativeSetAutoBuyWl(JNIEnv* env, jobject, jlong id,
    jboolean enabled, jstring jvending, jint gems, jstring jdrop) {
    try {
        auto* bot = jniBot(id);
        std::string vending, drop;
        if (!bot || gems < 0 || !jniString(env, jvending, vending) || !jniString(env, jdrop, drop)) return JNI_FALSE;
        auto config = bot->configSnapshot();
        config.autoBuyWl = enabled;
        config.autoBuyWlVendingWorld = std::move(vending);
        config.autoBuyWlGems = static_cast<uint64_t>(gems);
        config.autoBuyWlDrop = std::move(drop);
        bot->updateConfig(std::move(config));
        return JNI_TRUE;
    } catch (...) { return JNI_FALSE; }
}
extern "C" JNIEXPORT jboolean JNICALL
Java_com_zephyr_mobile_NativeLogin_nativeSetChatSpam(JNIEnv* env, jobject, jlong id,
    jint intervalMs, jboolean randomInterval, jobjectArray jmessages) {
    try {
        auto* bot = jniBot(id);
        bot::BotConfig::ChatSpamSettings settings;
        if (!bot || !jniStrings(env, jmessages, settings.messages)) return JNI_FALSE;
        settings.intervalMs = static_cast<uint32_t>(intervalMs);
        settings.randomInterval = randomInterval;
        bot->setChatSpam(std::move(settings));
        return JNI_TRUE;
    } catch (...) { return JNI_FALSE; }
}
extern "C" JNIEXPORT jboolean JNICALL
Java_com_zephyr_mobile_NativeLogin_nativeChatSpamToggle(JNIEnv*, jobject, jlong id, jboolean start) {
    try {
        auto* bot = jniBot(id);
        if (!bot) return JNI_FALSE;
        if (!start) {
            bot->stopChatSpam();
            return JNI_TRUE;
        }
        {
            std::lock_guard lock(licenseMutex);
            license.refresh();
            if (!license.isActive() || !license.hasFeature(core::Feature::Automation)) return JNI_FALSE;
        }
        return bot->startChatSpam().isOk() ? JNI_TRUE : JNI_FALSE;
    } catch (...) { return JNI_FALSE; }
}
extern "C" JNIEXPORT jint JNICALL
Java_com_zephyr_mobile_NativeLogin_nativeChatSpamRunning(JNIEnv*, jobject, jlong id) {
    try {
        auto* bot = jniBot(id);
        return bot && bot->chatSpamSentCount().has_value() ? 1 : 0;
    } catch (...) { return 0; }
}
extern "C" JNIEXPORT jboolean JNICALL
Java_com_zephyr_mobile_NativeLogin_nativeStartTask(JNIEnv* env, jobject, jlong id, jstring jkind) {
    try {
        std::string kind;
        auto* bot = jniBot(id);
        if (!bot || !jniString(env, jkind, kind)) return JNI_FALSE;
        if (!jniAutomationReady(bot)) return JNI_FALSE;
        const auto config = bot->configSnapshot();
        bot::TaskPtr task;
        if (kind == "factory") {
            auto candidate = std::make_shared<bot::FactoryTask>(config.factory);
            if (!candidate->validate(*bot).isOk()) return JNI_FALSE;
            task = std::move(candidate);
        } else if (kind == "geiger") {
            task = std::make_shared<bot::AutoGeigerTask>(config.autoGeiger);
        } else if (kind == "cook") {
            task = std::make_shared<bot::AutoCookTask>(config.cooking);
        } else if (kind == "malady") {
            task = std::make_shared<bot::MaladyTask>(config.malady);
        } else if (kind == "ghost") {
            task = std::make_shared<bot::AutoGhostTask>(config.autoGhost);
        } else if (kind == "surgery") {
            task = std::make_shared<bot::LiveDialogTask>(bot::LiveDialogTask::Kind::Surgery, config.surgeryActivity);
        } else {
            return JNI_FALSE;
        }
        return jniEnqueue(bot, std::move(task)) ? JNI_TRUE : JNI_FALSE;
    } catch (...) { return JNI_FALSE; }
}
extern "C" JNIEXPORT jstring JNICALL
Java_com_zephyr_mobile_NativeLogin_nativeLastDialog(JNIEnv* env, jobject, jlong id) {
    try {
        auto* bot = jniBot(id);
        if (!bot) return nullptr;
        const std::string name = bot->lastDialog().name;
        return name.empty() ? nullptr : env->NewStringUTF(name.c_str());
    } catch (...) { return nullptr; }
}

// World dialog snapshot: one line per element, fields tab-separated, every
// string value escaped (\\, \t, \n, \r as literal two-char sequences) so a
// value can never collide with the framing. Growtopia colour codes are
// stripped with game::colorStripped (the PC path) from every label the UI
// draws; TXT.displayText stays raw like the desktop's, TXT.text is stripped.
namespace {
std::string dialogEscapeField(std::string_view text) {
    std::string out;
    out.reserve(text.size());
    for (const char c : text) {
        switch (c) {
        case '\\': out += "\\\\"; break;
        case '\t': out += "\\t"; break;
        case '\n': out += "\\n"; break;
        case '\r': out += "\\r"; break;
        default: out += c; break;
        }
    }
    return out;
}
std::string dialogStrippedField(std::string_view text) {
    return dialogEscapeField(game::colorStripped(text));
}
} // namespace

extern "C" JNIEXPORT jstring JNICALL
Java_com_zephyr_mobile_NativeLogin_nativeWorldDialog(JNIEnv* env, jobject, jlong id) {
    try {
        auto* bot = jniBot(id);
        if (!bot) return env->NewStringUTF("");
        const auto dialog = bot->lastDialog();
        if (dialog.sequence == 0) return env->NewStringUTF("");
        std::string out;
        out += "META\t" + std::to_string(dialog.sequence) + "\t" +
               dialogStrippedField(dialog.name) + "\t" +
               dialogStrippedField(dialog.title) + "\t" +
               (dialog.quickExit ? "1" : "0") + "\t" +
               dialogEscapeField(std::string(1, dialog.defaultColor)) + "\n";
        for (const auto& [key, value] : dialog.embedded) {
            out += "EMB\t" + dialogEscapeField(key) + "\t" + dialogEscapeField(value) + "\n";
        }
        for (const auto& row : dialog.rows) {
            out += "ROW\t" + std::to_string(static_cast<int>(row.kind)) + "\t" +
                   std::to_string(row.index) + "\t" + std::to_string(row.icon) + "\t" +
                   (row.large ? "1" : "0") + "\t" + dialogStrippedField(row.text) + "\n";
        }
        out += "TXT\t" + dialogStrippedField(dialog.text) + "\t" +
               dialogEscapeField(dialog.displayText) + "\n";
        out += "CANCEL\t" + dialogStrippedField(dialog.cancelLabel) + "\n";
        for (const auto& button : dialog.buttons) {
            // Button has no large field on desktop; encoded 0 to keep the shape.
            out += "BTN\t" + dialogEscapeField(button.id) + "\t" +
                   dialogStrippedField(button.label) + "\t" +
                   (button.legacy ? "1" : "0") + "\t" + (button.footer ? "1" : "0") + "\t0\n";
        }
        for (const auto& input : dialog.inputs) {
            out += "INP\t" + dialogEscapeField(input.callback) + "\t" +
                   dialogStrippedField(input.placeholder) + "\t" +
                   dialogEscapeField(input.value) + "\t" + std::to_string(input.maxLength) + "\t" +
                   (input.password ? "1" : "0") + "\t" + (input.playerPicker ? "1" : "0") + "\n";
        }
        for (const auto& checkbox : dialog.checkboxes) {
            out += "CHK\t" + dialogEscapeField(checkbox.callback) + "\t" +
                   dialogStrippedField(checkbox.label) + "\t" +
                   (checkbox.checked ? "1" : "0") + "\n";
        }
        return env->NewStringUTF(out.c_str());
    } catch (...) { return env->NewStringUTF(""); }
}
extern "C" JNIEXPORT jboolean JNICALL
Java_com_zephyr_mobile_NativeLogin_nativeRequestTileAction(JNIEnv*, jobject, jlong id,
    jint kind, jint x, jint y) {
    try {
        auto session = lookup(id);
        if (!session || kind < 0 || kind > 2) return JNI_FALSE;
        return session->requestTileAction(kind, x, y) ? JNI_TRUE : JNI_FALSE;
    } catch (...) { return JNI_FALSE; }
}
extern "C" JNIEXPORT jint JNICALL
Java_com_zephyr_mobile_NativeLogin_nativeTileActionResult(JNIEnv*, jobject, jlong id) {
    try {
        auto session = lookup(id);
        return session ? session->takeTileActionResult() : -1;
    } catch (...) { return -1; }
}
extern "C" JNIEXPORT jboolean JNICALL
Java_com_zephyr_mobile_NativeLogin_nativeRequestDialogReply(JNIEnv* env, jobject, jlong id,
    jlong sequence, jstring jfields) {
    try {
        auto session = lookup(id);
        std::string fields;
        if (!session || sequence == 0 || !fromJava(env, jfields, fields)) return JNI_FALSE;
        return session->requestDialogReply(static_cast<uint64_t>(sequence), std::move(fields)) ? JNI_TRUE : JNI_FALSE;
    } catch (...) { return JNI_FALSE; }
}
extern "C" JNIEXPORT jint JNICALL
Java_com_zephyr_mobile_NativeLogin_nativeDialogReplyResult(JNIEnv*, jobject, jlong id) {
    try {
        auto session = lookup(id);
        return session ? session->takeDialogReplyResult() : -1;
    } catch (...) { return -1; }
}

// ---------------------------------------------------------------------------
// Lua scripting (PC parity)
//
// A script binds to a bot session. The session worker pumps it; the JNI only
// stores the request. Stop runs from the UI thread and is safe: LuaScript
// serialises every entry into its state, so it waits for the current step.
// ---------------------------------------------------------------------------
static std::string jsonEscape(const std::string& value) {
    std::string out;
    out.reserve(value.size() + 8);
    for (const char character : value) {
        const auto byte = static_cast<unsigned char>(character);
        switch (byte) {
        case '"': out += "\\\""; break;
        case '\\': out += "\\\\"; break;
        case '\b': out += "\\b"; break;
        case '\f': out += "\\f"; break;
        case '\n': out += "\\n"; break;
        case '\r': out += "\\r"; break;
        case '\t': out += "\\t"; break;
        default:
            if (byte < 0x20) {
                char buffer[7];
                std::snprintf(buffer, sizeof(buffer), "\\u%04x", byte);
                out += buffer;
            } else {
                out += character;
            }
        }
    }
    return out;
}
extern "C" JNIEXPORT jint JNICALL
Java_com_zephyr_mobile_NativeLogin_nativeScriptRun(JNIEnv* env, jobject, jlong id, jstring jname, jstring jsource) {
    try {
        std::string name, source;
        if (!fromJava(env, jname, name) || !fromJava(env, jsource, source) || name.empty())
            return static_cast<jint>(core::ErrorCode::INVALID_ARGUMENT);
        // License gate intentionally bypassed for this probe build (owner request).

        ensureUiLogging();
        if (id == 0) {
            return android::ScriptHost::instance().run(std::move(name), std::move(source), nullptr, 0);
        }
        auto session = lookup(id);
        if (!session) return static_cast<jint>(core::ErrorCode::BOT_NOT_FOUND);
        return session->runScript(name, source);
    } catch (...) { return static_cast<jint>(core::ErrorCode::UNKNOWN); }
}
extern "C" JNIEXPORT void JNICALL
Java_com_zephyr_mobile_NativeLogin_nativeScriptStop(JNIEnv*, jobject) {
    android::ScriptHost::instance().stop();
}
extern "C" JNIEXPORT jstring JNICALL
Java_com_zephyr_mobile_NativeLogin_nativeScriptStatus(JNIEnv* env, jobject) {
    auto& host = android::ScriptHost::instance();
    std::string out = "{\"state\":";
    out += std::to_string(host.state());
    out += ",\"errorCode\":";
    out += std::to_string(host.errorCode());
    out += ",\"error\":\"" + jsonEscape(sanitizeLogField(host.lastError()));
    out += "\",\"name\":\"" + jsonEscape(sanitizeLogField(host.scriptName()));
    out += "\",\"stats\":\"" + jsonEscape(sanitizeLogField(host.stats()));
    out += "\",\"running\":";
    out += host.running() ? "true" : "false";
    out += "}";
    return env->NewStringUTF(out.c_str());
}
extern "C" JNIEXPORT jobjectArray JNICALL
Java_com_zephyr_mobile_NativeLogin_nativeScriptList(JNIEnv* env, jobject) {
    try {
        auto files = android::ScriptHost::instance().files();
        jclass stringClass = env->FindClass("java/lang/String");
        if (!stringClass) return nullptr;
        jobjectArray result = env->NewObjectArray(static_cast<jsize>(files.size()), stringClass, nullptr);
        env->DeleteLocalRef(stringClass);
        if (!result) return nullptr;
        for (jsize i = 0; i < static_cast<jsize>(files.size()); ++i) {
            const auto& file = files[static_cast<size_t>(i)];
            const std::string row = sanitizeLogField(file.name) + "\t" + std::to_string(file.size) + "\t" + std::to_string(file.modifiedMs);
            jstring value = env->NewStringUTF(row.c_str());
            if (!value) return nullptr;
            env->SetObjectArrayElement(result, i, value);
            env->DeleteLocalRef(value);
            if (env->ExceptionCheck()) return nullptr;
        }
        return result;
    } catch (...) { return nullptr; }
}
extern "C" JNIEXPORT jstring JNICALL
Java_com_zephyr_mobile_NativeLogin_nativeScriptRead(JNIEnv* env, jobject, jstring jname) {
    std::string name, out;
    if (!fromJava(env, jname, name)) return nullptr;
    if (!android::ScriptHost::instance().readFile(name, out)) return nullptr;
    return env->NewStringUTF(sanitizeLogField(out).c_str());
}
extern "C" JNIEXPORT jboolean JNICALL
Java_com_zephyr_mobile_NativeLogin_nativeScriptWrite(JNIEnv* env, jobject, jstring jname, jstring jsource) {
    std::string name, source, error;
    if (!fromJava(env, jname, name) || !fromJava(env, jsource, source)) return JNI_FALSE;
    if (!android::ScriptHost::instance().writeFile(name, source, error)) return JNI_FALSE;
    return JNI_TRUE;
}
extern "C" JNIEXPORT jboolean JNICALL
Java_com_zephyr_mobile_NativeLogin_nativeScriptDelete(JNIEnv* env, jobject, jstring jname) {
    std::string name;
    if (!fromJava(env, jname, name)) return JNI_FALSE;
    return android::ScriptHost::instance().deleteFile(name) ? JNI_TRUE : JNI_FALSE;
}
#endif

extern "C" JNIEXPORT jint JNICALL
Java_com_zephyr_mobile_NativeLogin_nativeStatus(JNIEnv*, jobject, jlong id) {
    auto session = lookup(id);
    return session ? session->state() : 0;
}
extern "C" JNIEXPORT jint JNICALL
Java_com_zephyr_mobile_NativeLogin_nativeError(JNIEnv*, jobject, jlong id) {
    auto session = lookup(id);
    return session ? session->error() : 0;
}
extern "C" JNIEXPORT jstring JNICALL
Java_com_zephyr_mobile_NativeLogin_nativeAuthenticatedLtoken(JNIEnv* env, jobject, jlong id) {
    auto session = lookup(id);
    if (!session) return nullptr;
    std::string token = session->authenticatedToken();
    if (token.empty()) return nullptr;
    jstring result = env->NewStringUTF(token.c_str());
    eraseSecret(token);
    return result;
}
extern "C" JNIEXPORT void JNICALL
Java_com_zephyr_mobile_NativeLogin_nativeStop(JNIEnv*, jobject, jlong id) {
    std::shared_ptr<LoginSession> session;
    {
        std::lock_guard lock(sessionsMutex);
        auto it = sessions.find(id);
        if (it == sessions.end()) return;
        session = it->second.session;
    }
    session->stop();
}

extern "C" JNIEXPORT void JNICALL
Java_com_zephyr_mobile_NativeLogin_nativeRelease(JNIEnv*, jobject, jlong id) {
    std::lock_guard lock(sessionsMutex);
    sessions.erase(id);
}

// Fetches the live Google OAuth entry URL from Growtopia's dashboard using the
// bot's session identity (rid/mac/wk) and optional SOCKS5 proxy, matching PC
// BotsPanel::startGoogleSignIn. Returns "OK\t<url>" or "ERR\t<message>".
extern "C" JNIEXPORT jstring JNICALL
Java_com_zephyr_mobile_NativeLogin_nativeFetchGoogleSignInUrl(
    JNIEnv* env, jobject, jstring jrid, jstring jmac, jstring jwk,
    jstring jproxyHost, jint proxyPort, jstring jproxyUser, jstring jproxyPassword) {
    try {
        std::string rid, mac, wk, host, user, password;
        if (!fromJava(env, jrid, rid) || !fromJava(env, jmac, mac) || !fromJava(env, jwk, wk) ||
            !fromJava(env, jproxyHost, host) || !fromJava(env, jproxyUser, user) ||
            !fromJava(env, jproxyPassword, password)) {
            return env->NewStringUTF("ERR\tInvalid arguments");
        }
        // License gate intentionally bypassed for this probe build (owner request).

        ensureUiLogging();
        bot::GrowtopiaAuthenticator auth;
        if (!rid.empty() && !mac.empty() && !wk.empty()) {
            auth.setIdentity(std::move(rid), std::move(mac), std::move(wk));
        }
        if (!host.empty() && proxyPort > 0 && proxyPort <= 65535) {
            net::Socks5Options options;
            options.host = std::move(host);
            options.port = static_cast<uint16_t>(proxyPort);
            options.username = std::move(user);
            options.password = std::move(password);
            auth.setProxy(std::move(options));
        }
        eraseSecret(password);
        const auto links = auth.fetchDashboardLinks();
        if (links.hasError()) {
            const std::string msg = "ERR\t" + sanitizeLogField(links.error().toString());
            return env->NewStringUTF(msg.c_str());
        }
        if (links.value().google.empty()) {
            return env->NewStringUTF("ERR\tDashboard carried no Google sign-in link");
        }
        const std::string reply = "OK\t" + sanitizeLogField(links.value().google);
        return env->NewStringUTF(reply.c_str());
    } catch (...) {
        return env->NewStringUTF("ERR\tUnexpected error fetching Google sign-in URL");
    }
}

// The login-choice page the browser can open without the KLV-signed dashboard
// POST. Used when the dashboard is rate limiting our request.
extern "C" JNIEXPORT jstring JNICALL
Java_com_zephyr_mobile_NativeLogin_nativeLoginChoiceUrl(JNIEnv* env, jobject) {
    try {
        const auto constants = game::growtopiaConstants();
        const std::string url = "https://login.growtopiagame.com/player/login/dashboard?valKey=" + constants.valKey;
        return env->NewStringUTF(url.c_str());
    } catch (...) { return nullptr; }
}

// Exchanges the grow://?token=... redirect from the system browser for the
// game ltoken. Two request shapes are measured on desktop
// (GrowtopiaAuthenticator): the seller shape claims the macOS client
// (platformID|2,1,1, MACOS64 UA, protocol-217 KLV) and is the only claim the
// endpoint still answers with the validate redirect; the legacy shape is
// kept as the second attempt. When neither answers JSON, the reply is the
// login-choice HTML page — candidates are lifted from its links/inputs and
// exchanged in turn. Last resort is the redirect token itself: desktop
// stores the browser token as the bot ltoken and lets the engine refresh it
// at login, which is strictly better than discarding a token the door may
// still accept.
extern "C" JNIEXPORT jstring JNICALL
Java_com_zephyr_mobile_NativeLogin_nativeExchangeGoogleRedirect(
    JNIEnv* env, jobject, jstring jredirect, jstring jrid, jstring jmac, jstring jwk) {
    try {
        std::string redirect, givenRid, givenMac, givenWk;
        if (!fromJava(env, jredirect, redirect) || redirect.empty() || redirect.size() > 4096 ||
            !fromJava(env, jrid, givenRid) || !fromJava(env, jmac, givenMac) ||
            !fromJava(env, jwk, givenWk)) {
            return env->NewStringUTF("ERR\tInvalid redirect");
        }
        // License gate intentionally bypassed for this probe build (owner request).

        ensureUiLogging();
        const auto constants = game::growtopiaConstants();
        net::HttpClient http;
        const std::string checkUrl =
            "https://login.growtopiagame.com/player/growid/checktoken?valKey=" + constants.valKey;
        const std::string freshRid = givenRid.empty() ? game::generateRid() : givenRid;
        const std::string freshMac = givenMac.empty() ? game::randomMac() : givenMac;
        const std::string freshWk = givenWk.empty() ? game::randomHex(32) : givenWk;

        const auto tokenFrom = [](const std::string& body) {
            const size_t key = body.find("\"token\"");
            if (key == std::string::npos) return std::string();
            const size_t colon = body.find(':', key);
            if (colon == std::string::npos) return std::string();
            const size_t openQuote = body.find('"', colon + 1);
            if (openQuote == std::string::npos) return std::string();
            const size_t closeQuote = body.find('"', openQuote + 1);
            if (closeQuote == std::string::npos) return std::string();
            const std::string raw = body.substr(openQuote + 1, closeQuote - openQuote - 1);
            // The JSON escapes '/' as "\/"; undo backslash escapes so the
            // token goes on the wire as the server minted it.
            std::string out;
            out.reserve(raw.size());
            for (size_t i = 0; i < raw.size(); ++i) {
                if (raw[i] == '\\' && i + 1 < raw.size()) {
                    out.push_back(raw[i + 1]);
                    ++i;
                } else {
                    out.push_back(raw[i]);
                }
            }
            return out;
        };
        const auto percentDecode = [](std::string_view text) {
            std::string out;
            out.reserve(text.size());
            const auto hexVal = [](char c) -> int {
                if (c >= '0' && c <= '9') return c - '0';
                if (c >= 'a' && c <= 'f') return c - 'a' + 10;
                if (c >= 'A' && c <= 'F') return c - 'A' + 10;
                return -1;
            };
            for (size_t i = 0; i < text.size(); ++i) {
                if (text[i] == '%' && i + 2 < text.size()) {
                    const int hi = hexVal(text[i + 1]);
                    const int lo = hexVal(text[i + 2]);
                    if (hi >= 0 && lo >= 0) {
                        out.push_back(static_cast<char>(hi * 16 + lo));
                        i += 2;
                        continue;
                    }
                }
                // '+' stays: it is a base64 character here, not a space.
                out.push_back(text[i]);
            }
            return out;
        };

        std::string lastPage;
        std::string lastLocation;
        std::string lastMessage;
        int lastStatus = 0;
        // The server's own refusal text ("Please try login again.", ...),
        // surfaced to the user instead of a bare status code.
        const auto messageFrom = [](const std::string& body) {
            const size_t key = body.find("\"message\"");
            if (key == std::string::npos) return std::string();
            const size_t colon = body.find(':', key);
            if (colon == std::string::npos) return std::string();
            const size_t openQuote = body.find('"', colon + 1);
            if (openQuote == std::string::npos) return std::string();
            const size_t closeQuote = body.find('"', openQuote + 1);
            if (closeQuote == std::string::npos) return std::string();
            std::string out;
            for (size_t i = openQuote + 1; i < closeQuote; ++i) {
                if (body[i] == '\\' && i + 1 < closeQuote) { out.push_back(body[i + 1]); ++i; }
                else out.push_back(body[i]);
            }
            return out;
        };
        const auto absolutize = [](std::string location) {
            if (location.rfind("http", 0) == 0) return location;
            if (!location.empty() && location.front() == '/')
                return "https://login.growtopiagame.com" + location;
            return "https://login.growtopiagame.com/" + location;
        };
        const auto exchangeOnce = [&](const std::string& refreshToken, const std::string& clientData,
                                      const std::string& ua) -> std::string {
            net::HttpRequest request;
            request.method = net::HttpRequest::Method::Post;
            request.url = checkUrl;
            request.timeoutMs = 15000;
            request.userAgent = ua;
            request.followRedirects = false;
            request.formFields = {{"refreshToken", refreshToken}, {"clientData", clientData}};
            auto response = http.perform(request);
            if (response.hasError()) {
                lastStatus = 0;
                return {};
            }
            const auto& reply = response.value();
            lastStatus = reply.statusCode;
            lastPage = reply.body;
            lastLocation = reply.header("location");
            if (auto message = messageFrom(reply.body); !message.empty()) lastMessage = message;
            if (reply.statusCode >= 300 && reply.statusCode < 400 &&
                lastLocation.find("/player/growid/validate/checktoken/") != std::string::npos) {
                net::HttpRequest follow;
                follow.method = net::HttpRequest::Method::Get;
                follow.url = absolutize(lastLocation);
                follow.timeoutMs = 15000;
                follow.userAgent = ua;
                follow.followRedirects = false;
                auto page = http.perform(follow);
                if (page.hasValue()) {
                    if (auto message = messageFrom(page.value().body); !message.empty()) lastMessage = message;
                    return tokenFrom(page.value().body);
                }
                return {};
            }
            return tokenFrom(reply.body);
        };

        // The seller shape's meta comes from server_data claimed as macOS
        // (platform=2, protocol=217), exactly as the desktop flow fetches it.
        constexpr const char* kSellerUa = "UbiServices_SDK_2022.Release.9_MACOS64";
        std::string sellerMeta;
        {
            net::HttpRequest request;
            request.method = net::HttpRequest::Method::Post;
            request.url = "https://www.growtopia1.com/growtopia/server_data.php";
            request.timeoutMs = 15000;
            request.userAgent = kSellerUa;
            request.followRedirects = false;
            request.formFields = {{"version", constants.gameVersion},
                                  {"platform", "2"},
                                  {"protocol", "217"}};
            auto response = http.perform(request);
            if (response.hasValue() && response.value().ok()) {
                const std::string& body = response.value().body;
                const size_t at = body.find("meta|");
                if (at != std::string::npos) {
                    const size_t end = body.find('\n', at);
                    sellerMeta = body.substr(at + 5,
                                             end == std::string::npos ? std::string::npos : end - at - 5);
                }
            }
        }
        const auto sellerKlv = [&]() {
            static const char* kKeys[5] = {
                "832aac071ffbcfc15bfe1d0a7ad15221",
                "709296ddd04fc4074a7b443ecc0799aa",
                "623de1e8fff22a2b3e0d7e01593e7c22",
                "bb835e5a57e6c88e2449499ca487ced2",
                "ea76e4d6009282186063fe9465f2d9ab",
            };
            const auto md5u = [](const std::string& s) {
                std::string hex = zephyr::crypto::md5Hex(s);
                for (char& ch : hex) {
                    if (ch >= 'a' && ch <= 'f') ch = static_cast<char>(ch - 'a' + 'A');
                }
                return hex;
            };
            return md5u(md5u(md5u(std::string(constants.gameVersion))) + kKeys[0] +
                        md5u(md5u(md5u("217"))) + kKeys[1] + kKeys[2] +
                        md5u(md5u(freshRid)) + kKeys[3] + md5u(md5u("-506341481")) + kKeys[4]);
        };
        const auto sellerData = [&]() {
            std::string clientData;
            clientData += "tankIDName|laqelit\n";
            clientData += "tankIDPass|\n";
            clientData += "requestedName|\n";
            clientData += "f|1\n";
            clientData += "protocol|217\n";
            clientData += "game_version|" + constants.gameVersion + "\n";
            clientData += "fz|21568536\n";
            clientData += "cbits|1024\n";
            clientData += "player_age|25\n";
            clientData += "GDPR|1\n";
            clientData += "category|_-5100\n";
            clientData += "totalPlaytime|0\n";
            clientData += "klv|" + sellerKlv() + "\n";
            clientData += "hash2|-1705591661\n";
            clientData += "meta|" + sellerMeta + "\n";
            clientData += "fhash|" + std::to_string(constants.fhash) + "\n";
            clientData += "rid|" + freshRid + "\n";
            clientData += "platformID|2,1,1\n";
            clientData += "deviceVersion|0\n";
            clientData += "country|us\n";
            clientData += "hash|-506341481\n";
            clientData += "mac|" + freshMac + "\n";
            clientData += "wk|" + freshWk + "\n";
            return clientData;
        };
        const auto legacyData = [&]() {
            const std::string hash = std::to_string(game::growtopiaHash(freshMac + "RT"));
            const std::string hash2 = std::to_string(game::growtopiaHash(game::randomHex(16) + "RT"));
            const std::string klv =
                game::computeKlv(constants.gameVersion, std::to_string(constants.protocol), freshRid);
            std::string clientData;
            clientData += "tankIDName|\n";
            clientData += "tankIDPass|\n";
            clientData += "requestedName|\n";
            clientData += "f|1\n";
            clientData += "protocol|" + std::to_string(constants.protocol) + "\n";
            clientData += "game_version|" + constants.gameVersion + "\n";
            clientData += "fz|" + std::to_string(constants.webFz) + "\n";
            clientData += "cbits|" + std::to_string(constants.webCbits) + "\n";
            clientData += "player_age|" + std::to_string(constants.webPlayerAge) + "\n";
            clientData += "GDPR|" + std::to_string(constants.webGdpr) + "\n";
            clientData += "FCMToken|\n";
            clientData += "category|_-5100\n";
            clientData += "totalPlaytime|0\n";
            clientData += "klv|" + klv + "\n";
            clientData += "hash2|" + hash2 + "\n";
            clientData += "meta|\n";
            clientData += "fhash|" + std::to_string(constants.fhash) + "\n";
            clientData += "rid|" + freshRid + "\n";
            clientData += "platformID|" + constants.webPlatformIds + "\n";
            clientData += "deviceVersion|0\n";
            clientData += "country|\n";
            clientData += "hash|" + hash + "\n";
            clientData += "mac|" + freshMac + "\n";
            clientData += "wk|" + freshWk + "\n";
            clientData += "zf|" + std::to_string(constants.webZf) + "\n";
            clientData += "lmode|1\n";
            return clientData;
        };

        // Sentinel-shaped capture: the redirect blob is
        // "validateUrl \n info \n token" (or a bare legacy token). Follow the
        // validate URL first and harvest its token, then try info/token as
        // refresh candidates, exactly like libsentinel's ResolveGoogle.
        std::vector<std::string> refreshCandidates;
        const auto considerRefresh = [&](const std::string& candidate) {
            if (candidate.size() < 20) return;
            if (std::ranges::find(refreshCandidates, candidate) == refreshCandidates.end() &&
                refreshCandidates.size() < 6)
                refreshCandidates.push_back(candidate);
        };
        const bool blobMode = redirect.find('\n') != std::string::npos;
        if (blobMode) {
            const size_t firstNl = redirect.find('\n');
            const size_t secondNl = redirect.find('\n', firstNl + 1);
            const std::string validateUrl = redirect.substr(0, firstNl);
            const std::string infoPart = secondNl == std::string::npos ? std::string()
                : redirect.substr(firstNl + 1, secondNl - firstNl - 1);
            const std::string tokenPart = secondNl == std::string::npos ? std::string()
                : redirect.substr(secondNl + 1);
            if (!validateUrl.empty()) {
                net::HttpRequest follow;
                follow.method = net::HttpRequest::Method::Get;
                follow.url = validateUrl;
                follow.timeoutMs = 15000;
                follow.userAgent = constants.servicesUserAgent;
                follow.followRedirects = false;
                if (auto page = http.perform(follow); page.hasValue()) {
                    lastPage = page.value().body;
                    if (auto message = messageFrom(page.value().body); !message.empty()) lastMessage = message;
                    considerRefresh(tokenFrom(page.value().body));
                    const std::string loc = page.value().header("location");
                    const size_t at = loc.find("token=");
                    if (at != std::string::npos) {
                        const size_t begin = at + 6;
                        const size_t end = loc.find_first_of("&#\"' <", begin);
                        considerRefresh(percentDecode(std::string_view(loc).substr(
                            begin, end == std::string::npos ? std::string::npos : end - begin)));
                    }
                }
            }
            considerRefresh(infoPart);
            considerRefresh(tokenPart);
        } else {
            considerRefresh(redirect);
        }

        std::string token;
        for (const std::string& candidate : refreshCandidates) {
            if (!sellerMeta.empty()) token = exchangeOnce(candidate, sellerData(), kSellerUa);
            if (token.empty()) token = exchangeOnce(candidate, legacyData(), constants.servicesUserAgent);
            if (!token.empty()) break;
        }

        if (token.empty()) {
            // HTML answers: the login-choice page carries its pending token in
            // links and hidden fields. Lift every candidate and exchange each
            // in turn; a candidate that is itself a validate URL is followed
            // by exchangeOnce's redirect handling on the next round-trip.
            std::vector<std::string> pages;
            if (!lastPage.empty()) pages.push_back(lastPage);
            if (!lastLocation.empty()) {
                net::HttpRequest follow;
                follow.method = net::HttpRequest::Method::Get;
                follow.url = absolutize(lastLocation);
                follow.timeoutMs = 15000;
                follow.userAgent = constants.servicesUserAgent;
                follow.followRedirects = false;
                auto page = http.perform(follow);
                if (page.hasValue()) pages.push_back(page.value().body);
                const std::string locToken = [&]() {
                    const size_t at = lastLocation.find("token=");
                    if (at == std::string::npos) return std::string();
                    const size_t begin = at + 6;
                    const size_t end = lastLocation.find_first_of("&#\"' <", begin);
                    return percentDecode(std::string_view(lastLocation).substr(
                        begin, end == std::string::npos ? std::string::npos : end - begin));
                }();
                if (!locToken.empty()) pages.push_back(locToken);
            }
            std::vector<std::string> candidates;
            const auto consider = [&](std::string candidate) {
                if (candidate.size() < 20 || candidate == redirect) return;
                if (std::ranges::find(candidates, candidate) == candidates.end() &&
                    candidates.size() < 4) {
                    candidates.push_back(std::move(candidate));
                }
            };
            for (const std::string& page : pages) {
                consider(tokenFrom(page));
                for (size_t at = page.find("token="); at != std::string::npos;
                     at = page.find("token=", at + 6)) {
                    const size_t begin = at + 6;
                    const size_t end = page.find_first_of("&#\"' <)", begin);
                    consider(percentDecode(std::string_view(page).substr(
                        begin, end == std::string::npos ? std::string::npos : end - begin)));
                }
                for (size_t at = page.find("name=\"token\""); at != std::string::npos;
                     at = page.find("name=\"token\"", at + 1)) {
                    const size_t valueAt = page.find("value=\"", at);
                    if (valueAt == std::string::npos || valueAt > at + 200) continue;
                    const size_t begin = valueAt + 7;
                    const size_t end = page.find('"', begin);
                    if (end != std::string::npos)
                        consider(percentDecode(std::string_view(page).substr(begin, end - begin)));
                }
            }
            for (const std::string& candidate : candidates) {
                if (!sellerMeta.empty()) {
                    token = exchangeOnce(candidate, sellerData(), kSellerUa);
                    if (!token.empty()) break;
                }
                token = exchangeOnce(candidate, legacyData(), constants.servicesUserAgent);
                if (!token.empty()) break;
            }
        }

        if (token.empty() && !blobMode && redirect.size() >= 32) {
            // No exchange answered. Desktop stores the browser token as the
            // bot ltoken and lets the engine refresh it at login; a token the
            // door refuses then fails there with a named reason instead of
            // discarding a sign-in the user just completed.
            token = redirect;
        }
        if (token.empty()) {
            const std::string detail = lastMessage.empty() ? std::string()
                : " Growtopia answered: " + sanitizeLogField(lastMessage.substr(0, 200)) + ".";
            return env->NewStringUTF(
                ("ERR\tThe sign-in reply carried no token (status " +
                 std::to_string(lastStatus) + ");" + detail +
                 " finish the sign-in in the browser first").c_str());
        }
        return env->NewStringUTF(("OK\t" + sanitizeLogField(token)).c_str());
    } catch (...) {
        return env->NewStringUTF("ERR\tUnexpected error exchanging the sign-in redirect");
    }
}

#if defined(ZEPHYR_FULL_BOT_PROBE)
// ---------------------------------------------------------------------------
// WorldView snapshot: the same sprite rects the desktop WorldCanvas draws
// (game::tileSpriteRect / treeSpriteRects), flattened into draw commands
// for the Kotlin canvas, which decodes the tiles_page*.rttex atlases from
// APK assets. Commands IntArray: header [1, W, H, tileCmds, dropCmds];
// tile cmds (stride 8): [tileIndex, pageIndex, srcX, srcY, flip, tintR,
// tintG, tintB]; drop cmds (stride 6): [pageIndex, srcX, srcY, posX*64,
// posY*64, size*64] with size in tiles (0.7 like desktop's drop scale).
// Players string lines: name \t tileX \t tileY \t colorCode \t netId
// (0 other, 1 local, 2 lock owner, 3 lock access — the desktop name colours).
// Signs string lines: tileX \t tileY \t text.
// ---------------------------------------------------------------------------
namespace {
std::string jniSanitizeField(std::string_view text) {
    std::string out(text);
    for (char& c : out) if (c == '\t' || c == '\n' || c == '\r') c = ' ';
    return out;
}
struct WorldSnapshotData {
    std::vector<std::string> pages;
    std::vector<int32_t> commands;
    int width = 0;
    int height = 0;
    std::vector<game::Player> players;
    std::string signs;
    std::string name;
};
bool buildWorldSnapshot(bot::Bot* bot, WorldSnapshotData& out) {
    if (!bot || !bot->hasWorld()) return false;
    const auto* items = bot->items();
    if (!items) return false;
    out.players = bot->players().playerSnapshots();
    out.name = bot->world().name();
    auto& world = bot->world().world();
    {
        auto guard = world.readGuard();
        out.width = world.width();
        out.height = world.height();
        if (out.width <= 0 || out.height <= 0) return false;
        std::unordered_map<std::string, int32_t> pageIndex;
        auto pageFor = [&](const std::string& file) {
            auto [it, inserted] = pageIndex.try_emplace(file, static_cast<int32_t>(out.pages.size()));
            if (inserted) out.pages.push_back(file);
            return it->second;
        };
        std::vector<int32_t> tiles;
        std::vector<int32_t> drops;
        auto pushTile = [&](int32_t idx, int32_t page, const game::SpriteRect& rect, int32_t flip,
                            int32_t tr, int32_t tg, int32_t tb) {
            if (!rect.hasSprite()) return;
            tiles.insert(tiles.end(), {idx, page, rect.x, rect.y, flip, tr, tg, tb});
        };
        for (int32_t y = 0; y < out.height; ++y) {
            for (int32_t x = 0; x < out.width; ++x) {
                const auto* tile = world.tile(x, y);
                if (!tile) continue;
                const int32_t idx = y * out.width + x;
                const int32_t flip = tile->isFlippedX() ? 1 : 0;
                if (tile->background != 0) {
                    if (const auto* item = items->find(tile->background)) {
                        pushTile(idx, pageFor(item->textureFile),
                                 game::tileSpriteRect(world, x, y, true), flip, 255, 255, 255);
                    }
                }
                if (tile->foreground != 0) {
                    if (const auto* item = items->find(tile->foreground)) {
                        game::SpriteRect trunk, leaves;
                        const bool isTree = !tile->isSeedling() && item->isSeedItem() &&
                            game::treeSpriteRects(*item, trunk, leaves);
                        if (isTree) {
                            const int32_t page = pageFor(game::kTreeAtlas);
                            pushTile(idx, page, trunk, flip,
                                     item->baseColor.r, item->baseColor.g, item->baseColor.b);
                            pushTile(idx, page, leaves, flip,
                                     item->overlayColor.r, item->overlayColor.g, item->overlayColor.b);
                        } else {
                            pushTile(idx, pageFor(item->textureFile),
                                     game::tileSpriteRect(world, x, y, false), flip, 255, 255, 255);
                        }
                    }
                }
                if (tile->isSign() && !tile->signText.empty()) {
                    out.signs += std::to_string(x) + "\t" + std::to_string(y) + "\t" +
                        jniSanitizeField(game::colorStripped(tile->signText)) + "\n";
                }
            }
        }
        for (const auto& drop : world.droppedItems()) {
            if (drop.itemId == 0) continue;
            const auto* item = items->find(drop.itemId);
            if (!item) continue;
            const auto rect = game::itemSpriteRect(*items, drop.itemId);
            if (!rect.hasSprite()) continue;
            drops.insert(drops.end(), {pageFor(item->textureFile), rect.x, rect.y,
                static_cast<int32_t>((drop.x / 32.0f) * 64.0f + 0.5f),
                static_cast<int32_t>((drop.y / 32.0f) * 64.0f + 0.5f), 45});
        }
        out.commands = {1, out.width, out.height,
                        static_cast<int32_t>(tiles.size() / 8),
                        static_cast<int32_t>(drops.size() / 6)};
        out.commands.insert(out.commands.end(), tiles.begin(), tiles.end());
        out.commands.insert(out.commands.end(), drops.begin(), drops.end());
    }
    // Player name colours are computed by worldPlayersText after the read
    // guard is released: hasLockAccess takes its own shared lock.
    return true;
}
std::string worldPlayersText(bot::Bot* bot, const WorldSnapshotData& snap) {
    if (!bot) return {};
    auto& world = bot->world().world();
    const int32_t lockIndex = world.worldLockIndex();
    const int32_t lockX = lockIndex >= 0 && snap.width > 0 ? lockIndex % snap.width : -1;
    const int32_t lockY = lockIndex >= 0 && snap.width > 0 ? lockIndex / snap.width : -1;
    uint32_t ownerUid = 0;
    if (lockIndex >= 0) {
        auto guard = world.readGuard();
        if (const auto* lockTile = world.tile(lockX, lockY)) ownerUid = lockTile->objectData;
    }
    std::string out;
    for (const auto& player : snap.players) {
        if (player.invisible && !player.isLocal) continue;
        int color = 0;
        if (player.isLocal) color = 1;
        else if (ownerUid != 0 && static_cast<uint32_t>(player.userId) == ownerUid) color = 2;
        else if (lockIndex >= 0 && player.userId != 0 &&
                 world.hasLockAccess(lockX, lockY, static_cast<uint32_t>(player.userId))) color = 3;
        // Player names arrive with Growtopia colour codes (backtick + palette
        // char, e.g. "`w" for white) — strip them like the dialog text does,
        // or the label draws the raw code in front of the name.
        out += jniSanitizeField(game::colorStripped(player.name));
        out += "\t" + std::to_string(player.x) + "\t" + std::to_string(player.y) +
               "\t" + std::to_string(color) + "\t" + std::to_string(player.netId) + "\n";
    }
    return out;
}
} // namespace

extern "C" JNIEXPORT jstring JNICALL
Java_com_zephyr_mobile_NativeLogin_nativeWorldName(JNIEnv* env, jobject, jlong id) {
    try {
        WorldSnapshotData snap;
        if (!buildWorldSnapshot(jniBot(id), snap)) return nullptr;
        return env->NewStringUTF(snap.name.c_str());
    } catch (...) { return nullptr; }
}
extern "C" JNIEXPORT jstring JNICALL
Java_com_zephyr_mobile_NativeLogin_nativeWorldPages(JNIEnv* env, jobject, jlong id) {
    try {
        WorldSnapshotData snap;
        if (!buildWorldSnapshot(jniBot(id), snap)) return nullptr;
        std::string joined;
        for (size_t i = 0; i < snap.pages.size(); ++i) {
            if (i) joined += '|';
            joined += snap.pages[i];
        }
        return env->NewStringUTF(joined.c_str());
    } catch (...) { return nullptr; }
}
extern "C" JNIEXPORT jintArray JNICALL
Java_com_zephyr_mobile_NativeLogin_nativeWorldCommands(JNIEnv* env, jobject, jlong id) {
    try {
        WorldSnapshotData snap;
        if (!buildWorldSnapshot(jniBot(id), snap)) return nullptr;
        auto result = env->NewIntArray(static_cast<jsize>(snap.commands.size()));
        if (result && !snap.commands.empty())
            env->SetIntArrayRegion(result, 0, static_cast<jsize>(snap.commands.size()), snap.commands.data());
        return result;
    } catch (...) { return nullptr; }
}
extern "C" JNIEXPORT jstring JNICALL
Java_com_zephyr_mobile_NativeLogin_nativeWorldPlayers(JNIEnv* env, jobject, jlong id) {
    try {
        auto* bot = jniBot(id);
        WorldSnapshotData snap;
        if (!buildWorldSnapshot(bot, snap)) return nullptr;
        return env->NewStringUTF(worldPlayersText(bot, snap).c_str());
    } catch (...) { return nullptr; }
}
extern "C" JNIEXPORT jstring JNICALL
Java_com_zephyr_mobile_NativeLogin_nativeWorldSigns(JNIEnv* env, jobject, jlong id) {
    try {
        WorldSnapshotData snap;
        if (!buildWorldSnapshot(jniBot(id), snap)) return nullptr;
        return env->NewStringUTF(snap.signs.c_str());
    } catch (...) { return nullptr; }
}
extern "C" JNIEXPORT jstring JNICALL
Java_com_zephyr_mobile_NativeLogin_nativeItemName(JNIEnv* env, jobject, jlong id, jint itemId) {
    try {
        auto* bot = jniBot(id);
        if (!bot || !bot->items() || itemId < 0) return nullptr;
        const auto* item = bot->items()->find(static_cast<uint32_t>(itemId));
        return env->NewStringUTF(item ? item->name.c_str() : "");
    } catch (...) { return nullptr; }
}
// Item sprite for a hotbar/icon: "<textureFile>\t<sx>\t<sy>\t<size>", or ""
// when there is no session/item/sprite (the Kotlin wrapper maps "" to null).
// itemSpriteRect is always the base variant, with no neighbour logic — exactly
// what an icon needs, unlike tileSpriteRect.
extern "C" JNIEXPORT jstring JNICALL
Java_com_zephyr_mobile_NativeLogin_nativeItemSprite(JNIEnv* env, jobject, jlong id, jint itemId) {
    try {
        auto* bot = jniBot(id);
        if (!bot || !bot->items() || itemId < 0) return env->NewStringUTF("");
        const auto* item = bot->items()->find(static_cast<uint32_t>(itemId));
        if (!item) return env->NewStringUTF("");
        const auto rect = game::itemSpriteRect(*bot->items(), static_cast<uint32_t>(itemId));
        if (!rect.hasSprite()) return env->NewStringUTF("");
        const std::string out = item->textureFile + "\t" + std::to_string(rect.x) + "\t" +
            std::to_string(rect.y) + "\t" + std::to_string(rect.size);
        return env->NewStringUTF(out.c_str());
    } catch (...) { return nullptr; }
}
// Bot-list row info from BotSnapshot (Bot.hpp): exactly 10 tab-separated
// fields, no trailing newline — level \t hasLevel(0/1) \t gems \t
// hasGems(0/1) \t socks5(0/1) \t activeProxy \t maladyName \t uptimeMs \t
// pingMs \t worldName. The first 7 fields (indices 0-6) are the original
// contract the List page parses; uptimeMs/pingMs/worldName are appended.
// Empty string when there is no session/bot (the Kotlin wrapper maps "" to null).
extern "C" JNIEXPORT jstring JNICALL
Java_com_zephyr_mobile_NativeLogin_nativeBotListInfo(JNIEnv* env, jobject, jlong id) {
    try {
        auto* bot = jniBot(id);
        if (!bot) return env->NewStringUTF("");
        const auto snap = bot->snapshot();
        const std::string out = std::to_string(snap.level) + "\t" + (snap.hasLevel ? "1" : "0") + "\t" +
            std::to_string(snap.gems) + "\t" + (snap.hasGemBalance ? "1" : "0") + "\t" +
            (snap.socks5 ? "1" : "0") + "\t" + jniSanitizeField(snap.activeProxy) + "\t" +
            (snap.hasMalady ? jniSanitizeField(snap.maladyName) : std::string()) + "\t" +
            std::to_string(snap.uptimeMs) + "\t" + std::to_string(snap.pingMs) + "\t" +
            jniSanitizeField(snap.worldName);
        return env->NewStringUTF(out.c_str());
    } catch (...) { return env->NewStringUTF(""); }
}
extern "C" JNIEXPORT jintArray JNICALL
Java_com_zephyr_mobile_NativeLogin_nativeWorldTile(JNIEnv* env, jobject, jlong id, jint x, jint y) {
    try {
        auto* bot = jniBot(id);
        if (!bot || !bot->hasWorld()) return nullptr;
        auto& world = bot->world().world();
        auto guard = world.readGuard();
        const auto* tile = world.tile(x, y);
        if (!tile) return nullptr;
        const int32_t values[] = {tile->foreground, tile->background,
                                  tile->isFlippedX() ? 1 : 0, tile->isSeedling() ? 1 : 0,
                                  tile->isSign() ? 1 : 0};
        auto result = env->NewIntArray(5);
        if (result) env->SetIntArrayRegion(result, 0, 5, values);
        return result;
    } catch (...) { return nullptr; }
}
extern "C" JNIEXPORT jboolean JNICALL
Java_com_zephyr_mobile_NativeLogin_nativeRequestWalkPath(JNIEnv*, jobject, jlong id, jint x, jint y) {
    try {
        auto session = lookup(id);
        return session && session->requestWalkPath(x, y) ? JNI_TRUE : JNI_FALSE;
    } catch (...) { return JNI_FALSE; }
}
extern "C" JNIEXPORT jboolean JNICALL
Java_com_zephyr_mobile_NativeLogin_nativeStopWalk(JNIEnv*, jobject, jlong id) {
    try {
        auto session = lookup(id);
        return session && session->requestStopWalk() ? JNI_TRUE : JNI_FALSE;
    } catch (...) { return JNI_FALSE; }
}
extern "C" JNIEXPORT jint JNICALL
Java_com_zephyr_mobile_NativeLogin_nativeWalking(JNIEnv*, jobject, jlong id) {
    try {
        auto session = lookup(id);
        return session && session->walking() ? 1 : 0;
    } catch (...) { return 0; }
}
// Automation start gate, so the UI can say WHY a start was refused instead
// of the old generic "connect the bot" for every cause:
// 0 allowed, 1 no session, 2 license inactive, 3 edition below Pro, 4 busy.
extern "C" JNIEXPORT jint JNICALL
Java_com_zephyr_mobile_NativeLogin_nativeAutomationGate(JNIEnv*, jobject, jlong id) {
    try {
        auto session = lookup(id);
        if (!session) return 1;
        {
            std::lock_guard lock(licenseMutex);
            license.refresh();
            if (!license.isActive()) return 2;
            if (!license.hasFeature(core::Feature::Automation)) return 3;
        }
        auto* bot = session->bot();
        if (!bot) return 1;
        auto* manager = bot->automation();
        return manager && manager->idle() ? 0 : 4;
    } catch (...) { return 1; }
}
extern "C" JNIEXPORT jstring JNICALL
Java_com_zephyr_mobile_NativeLogin_nativeLicenseEdition(JNIEnv* env, jobject) {
    try {
        std::lock_guard lock(licenseMutex);
        license.refresh();
        return env->NewStringUTF(core::toString(license.edition()));
    } catch (...) { return nullptr; }
}
// Inventory snapshot, desktop Inventory-tab shape: first line
// "capacity \t usedSlots", then one line per distinct item (gems excluded,
// like the desktop tab): id \t count \t clothingType \t wearable \t name.
extern "C" JNIEXPORT jstring JNICALL
Java_com_zephyr_mobile_NativeLogin_nativeInventory(JNIEnv* env, jobject, jlong id) {
    try {
        auto* bot = jniBot(id);
        if (!bot) return nullptr;
        const uint32_t capacity = bot->serverInventoryCapacity();
        std::string out = std::to_string(capacity) + "\t" +
            std::to_string(bot->inventory().usedSlots()) + "\n";
        if (capacity != 0) {
            const auto* items = bot->items();
            for (const auto& entry : bot->inventory().entries()) {
                if (entry.id == 0 || entry.id == game::kGemItemId) continue;
                const auto* def = items ? items->find(entry.id) : nullptr;
                const int wearable = def && (def->actionType == game::itemType::kClothing ||
                    def->category == game::ItemCategory::Clothing) ? 1 : 0;
                out += std::to_string(entry.id) + "\t" + std::to_string(entry.count) + "\t" +
                    std::to_string(def ? def->clothingType : 0) + "\t" + std::to_string(wearable) +
                    "\t" + jniSanitizeField(def ? def->name : std::string()) + "\n";
            }
        }
        return env->NewStringUTF(out.c_str());
    } catch (...) { return nullptr; }
}
extern "C" JNIEXPORT jboolean JNICALL
Java_com_zephyr_mobile_NativeLogin_nativeRequestInvAction(JNIEnv*, jobject, jlong id,
    jint kind, jint itemId, jint count, jint slot) {
    try {
        auto session = lookup(id);
        if (!session || itemId < 0 || itemId > 65535 || count < 0 || slot < 0) return JNI_FALSE;
        return session->requestInvAction(kind, static_cast<uint16_t>(itemId),
            static_cast<uint32_t>(count), static_cast<size_t>(slot)) ? JNI_TRUE : JNI_FALSE;
    } catch (...) { return JNI_FALSE; }
}
extern "C" JNIEXPORT jint JNICALL
Java_com_zephyr_mobile_NativeLogin_nativeInvActionResult(JNIEnv*, jobject, jlong id) {
    try {
        auto session = lookup(id);
        return session ? session->takeInvActionResult() : -1;
    } catch (...) { return -1; }
}
#endif

