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
#include <memory>
#include <mutex>
#include <string>
#include <thread>
#include <unordered_map>
#include "Bot/BotConnection.hpp"
#include "LicenseUrlValidation.hpp"
#if defined(ZEPHYR_FULL_BOT_PROBE)
#include "FullBotSession.hpp"
#include "Bot/ProxyHealth.hpp"
#include "AndroidSecureStorage.hpp"
#include "Core/Storage.hpp"
#include "Game/Items/ItemDatabase.hpp"
#include <android/asset_manager.h>
#include <android/asset_manager_jni.h>
#endif
#include "Core/Logger.hpp"
#include "Core/License.hpp"
#include "Core/Version.hpp"
#include "Network/LicenseClient.hpp"
#include "Network/HttpClient.hpp"
#include "Game/Net/GrowtopiaLogin.hpp"

namespace {
using namespace zephyr;
enum class SessionState : int { Connecting = 1, Online = 2, Failed = 3, Stopped = 4 };
std::mutex licenseMutex;
std::mutex licenseNetworkMutex;
core::LicenseManager license;
std::atomic<int> licenseError{0};
std::atomic<int> nextHeartbeatSeconds{300};
std::chrono::steady_clock::time_point lastLicenseContact{};

// A restored envelope must be confirmed by the server in this process first.
bool licenseContactValid() {
    return lastLicenseContact != std::chrono::steady_clock::time_point{} &&
           std::chrono::steady_clock::now() - lastLicenseContact < std::chrono::hours(24 * 7);
}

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
                        authorized = license.isActive() && licenseContactValid() && license.hasFeature(core::Feature::SingleBot);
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
class LoginSession {
public:
    LoginSession(uint32_t id, bot::BotConfig config)
        : bot_(id, std::move(config), *engineSecrets, [] {
            std::lock_guard lock(licenseMutex);
            license.refresh();
            return license.isActive() && licenseContactValid() && license.hasFeature(core::Feature::SingleBot);
        }, nullptr, engineItems.get(), [] {
            std::lock_guard lock(licenseMutex);
            license.refresh();
            return license.isActive() && licenseContactValid() && license.hasFeature(core::Feature::Automation);
        }) {}
    bool start() { return bot_.start(); }
    bool updateConfig(bot::BotConfig config) { return bot_.updateConfig(std::move(config)); }
    void stop() { bot_.stop(); }
    int state() const { return static_cast<int>(bot_.state()); }
    int error() const { return bot_.error(); }
    bool requestWarp(std::string_view world) { return bot_.requestWarp(world); }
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
        return parsed.hasValue() && parsed.value().secure && parsed.value().scheme == "https" &&
               !parsed.value().host.empty() && parsed.value().port != 0;
    } catch (...) { return false; }
}

std::shared_ptr<LoginSession> lookup(jlong id) {
    std::lock_guard lock(sessionsMutex);
    auto it = sessions.find(id);
    return it == sessions.end() ? nullptr : it->second.session;
}
}

// The ID comes from the Android framework, never from an input supplied by the UI.
extern "C" JNIEXPORT jboolean JNICALL
Java_com_zephyr_mobile_NativeLogin_nativeInitializeMachine(JNIEnv* env, jobject, jobject context) {
    if (!context) return JNI_FALSE;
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
    return license.isActive() && licenseContactValid() ? JNI_TRUE : JNI_FALSE;
}

// Network operations are synchronous and must only be called from a worker thread.
extern "C" JNIEXPORT jstring JNICALL
Java_com_zephyr_mobile_NativeLogin_nativeActivateCode(JNIEnv* env, jobject, jstring jcode,
                                                        jstring jurl, jboolean pollApproval) {
    try {
        std::string code, url;
        if (!fromJava(env, jcode, code) || !fromJava(env, jurl, url) || code.empty() ||
            code.size() > 256 || !validLicenseUrl(url)) {
            licenseError.store(static_cast<int>(core::ErrorCode::INVALID_ARGUMENT)); return nullptr;
        }
        const std::string machine = core::LicenseManager::machineId();
        if (machine.empty()) { eraseSecret(code); licenseError.store(static_cast<int>(core::ErrorCode::LICENSE_MACHINE_MISMATCH)); return nullptr; }
        std::lock_guard networkLock(licenseNetworkMutex);
        core::Logger::instance().setLevel(core::LogLevel::Off);
        net::HttpClient http; net::LicenseClient client(url, http); client.setFollowRedirects(false);
        auto response = client.activate(code, machine, ZEPHYR_VERSION_STRING, 15000, pollApproval);
        eraseSecret(code);
        if (response.hasError()) { licenseError.store(static_cast<int>(response.error().code())); return nullptr; }
        std::lock_guard lock(licenseMutex);
        const auto verified = license.activate(response.value().envelope);
        if (!verified.isOk() || !license.isActive()) {
            licenseError.store(static_cast<int>(license.lastError().code())); return nullptr;
        }
        lastLicenseContact = std::chrono::steady_clock::now();
        licenseError.store(0);
        return env->NewStringUTF(response.value().envelope.c_str());
    } catch (...) { licenseError.store(static_cast<int>(core::ErrorCode::UNKNOWN)); return nullptr; }
}

extern "C" JNIEXPORT jstring JNICALL
Java_com_zephyr_mobile_NativeLogin_nativeHeartbeat(JNIEnv* env, jobject, jstring jcode, jstring jurl) {
    try {
        std::string code, url;
        if (!fromJava(env, jcode, code) || !fromJava(env, jurl, url) || code.empty() ||
            code.size() > 256 || !validLicenseUrl(url)) {
            licenseError.store(static_cast<int>(core::ErrorCode::INVALID_ARGUMENT)); return nullptr;
        }
        const std::string machine = core::LicenseManager::machineId();
        if (machine.empty()) { eraseSecret(code); licenseError.store(static_cast<int>(core::ErrorCode::LICENSE_MACHINE_MISMATCH)); return nullptr; }
        std::lock_guard networkLock(licenseNetworkMutex);
        net::HttpClient http; net::LicenseClient client(url, http); client.setFollowRedirects(false);
        auto response = client.heartbeat(code, machine, ZEPHYR_VERSION_STRING, 15000);
        eraseSecret(code);
        std::lock_guard lock(licenseMutex);
        if (response.hasError()) {
            const auto& error = response.error();
            licenseError.store(static_cast<int>(error.code()));
            const bool unreachable = error.code() == core::ErrorCode::LICENSE_SERVER_UNREACHABLE && error.contextValue("reason").empty();
            if (!unreachable) license.deactivate();
            else {
                const auto now = std::chrono::steady_clock::now();
                if (lastLicenseContact == std::chrono::steady_clock::time_point{} ||
                    now - lastLicenseContact >= std::chrono::hours(24 * 7)) license.deactivate();
            }
            return nullptr;
        }
        const auto verified = license.activate(response.value().envelope);
        if (!verified.isOk() || !license.isActive()) {
            licenseError.store(static_cast<int>(license.lastError().code())); return nullptr;
        }
        lastLicenseContact = std::chrono::steady_clock::now();
        nextHeartbeatSeconds.store(static_cast<int>(std::clamp(response.value().nextInSeconds, 1u, 86400u)));
        licenseError.store(0);
        return env->NewStringUTF(response.value().envelope.c_str());
    } catch (...) { licenseError.store(static_cast<int>(core::ErrorCode::UNKNOWN)); return nullptr; }
}

extern "C" JNIEXPORT jint JNICALL
Java_com_zephyr_mobile_NativeLogin_nativeLicenseError(JNIEnv*, jobject) { return licenseError.load(); }
extern "C" JNIEXPORT jint JNICALL
Java_com_zephyr_mobile_NativeLogin_nativeNextHeartbeatSeconds(JNIEnv*, jobject) { return nextHeartbeatSeconds.load(); }
extern "C" JNIEXPORT void JNICALL
Java_com_zephyr_mobile_NativeLogin_nativeForgetLicense(JNIEnv*, jobject) {
    std::lock_guard lock(licenseMutex);
    license.deactivate(); lastLicenseContact = {}; licenseError.store(0);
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
    jstring jrid, jstring jmac, jstring jwk) {
    try {
        std::string name, secret, host, user, password, rid, mac, wk;
        if (!fromJava(env, jname, name) || !fromJava(env, jsecret, secret) ||
            !fromJava(env, jproxyHost, host) || !fromJava(env, jproxyUser, user) ||
            !fromJava(env, jproxyPassword, password) || !fromJava(env, jrid, rid) ||
            !fromJava(env, jmac, mac) || !fromJava(env, jwk, wk)) return 0;
        if (name.empty() || secret.empty() || rid.empty() || mac.empty() || wk.empty() ||
            user.size() > 255 || password.size() > 255 ||
            (!host.empty() && (proxyPort <= 0 || proxyPort > 65535)) ||
            (host.empty() && (proxyPort != 0 || !user.empty() || !password.empty()))) return 0;
        std::string key = name;
        std::transform(key.begin(), key.end(), key.begin(), [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
#if defined(ZEPHYR_FULL_BOT_PROBE)
        core::Logger::instance().setLevel(core::LogLevel::Off);
        std::lock_guard lock(sessionsMutex);
        if (!engineSecrets || !engineSecrets->available()) return 0;
        {
            std::lock_guard licenseLock(licenseMutex);
            license.refresh();
            if (!license.isActive() || !licenseContactValid() || !license.hasFeature(core::Feature::SingleBot) ||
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
        // Until the mobile log pipeline redacts every subsystem, keep native logs disabled.
        core::Logger::instance().setLevel(core::LogLevel::Off);
        std::lock_guard lock(sessionsMutex);
        {
            std::lock_guard licenseLock(licenseMutex);
            license.refresh();
            if (!license.isActive() || !licenseContactValid() || !license.hasFeature(core::Feature::SingleBot) ||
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
            if (!license.isActive() || !licenseContactValid() || !license.hasFeature(core::Feature::ItemDatabase)) return nullptr;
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
        core::Logger::instance().setLevel(core::LogLevel::Off);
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
