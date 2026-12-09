#include "AndroidSecureStorage.hpp"
#include "Core/Storage.hpp"
#include <mutex>

namespace {
JavaVM* vm = nullptr;
jobject backend = nullptr;
jmethodID loadMethod = nullptr, storeMethod = nullptr, eraseMethod = nullptr;
std::mutex guard;
struct Attached {
    JNIEnv* env = nullptr;
    bool attached = false;
    Attached() {
        if (!vm) return;
        jint state = vm->GetEnv(reinterpret_cast<void**>(&env), JNI_VERSION_1_6);
        if (state == JNI_EDETACHED) {
            attached = vm->AttachCurrentThread(&env, nullptr) == JNI_OK;
            if (!attached) env = nullptr;
        } else if (state != JNI_OK) env = nullptr;
    }
    ~Attached() { if (attached) vm->DetachCurrentThread(); }
};
zephyr::core::Error unavailable() { return {zephyr::core::ErrorCode::STORAGE_UNAVAILABLE, "Android credential storage unavailable"}; }
bool valid(std::string_view value) { return !value.empty() && value.find('\0') == std::string_view::npos; }
}
namespace zephyr::android {
bool initializeSecureStorage(JNIEnv* env, jobject instance) noexcept {
    if (!env || !instance) return false;
    std::lock_guard lock(guard);
    if (backend) return false;
    JavaVM* candidate = nullptr;
    if (env->GetJavaVM(&candidate) != JNI_OK) return false;
    jclass cls = env->GetObjectClass(instance);
    if (!cls) { if (env->ExceptionCheck()) env->ExceptionClear(); return false; }
    auto l = env->GetMethodID(cls, "load", "(Ljava/lang/String;)Ljava/lang/String;");
    auto s = env->GetMethodID(cls, "store", "(Ljava/lang/String;Ljava/lang/String;)Z");
    auto e = env->GetMethodID(cls, "erase", "(Ljava/lang/String;)Z");
    env->DeleteLocalRef(cls);
    if (env->ExceptionCheck()) { env->ExceptionClear(); return false; }
    if (!l || !s || !e) return false;
    jobject ref = env->NewGlobalRef(instance);
    if (!ref || env->ExceptionCheck()) { if (env->ExceptionCheck()) env->ExceptionClear(); return false; }
    vm = candidate; loadMethod = l; storeMethod = s; eraseMethod = e; backend = ref;
    return true;
}
}
namespace zephyr::core {
SecureStorage::SecureStorage(std::string path) : secretsPath_(std::move(path)) {
    std::lock_guard lock(guard); available_ = backend != nullptr;
}
Result<std::string> SecureStorage::load(std::string_view name) const {
    std::lock_guard lock(guard);
    if (!backend || !valid(name)) return unavailable();
    Attached a; if (!a.env) return unavailable();
    std::string n(name); jstring key = a.env->NewStringUTF(n.c_str());
    if (!key || a.env->ExceptionCheck()) { if (a.env->ExceptionCheck()) a.env->ExceptionClear(); return unavailable(); }
    auto result = static_cast<jstring>(a.env->CallObjectMethod(backend, loadMethod, key));
    a.env->DeleteLocalRef(key);
    if (a.env->ExceptionCheck()) { a.env->ExceptionClear(); return unavailable(); }
    if (!result) return Error(ErrorCode::BOT_CREDENTIALS_MISSING, "credential missing");
    const char* chars = a.env->GetStringUTFChars(result, nullptr);
    if (!chars) { if (a.env->ExceptionCheck()) a.env->ExceptionClear(); a.env->DeleteLocalRef(result); return unavailable(); }
    std::string value(chars);
    a.env->ReleaseStringUTFChars(result, chars); a.env->DeleteLocalRef(result);
    return value;
}
Status SecureStorage::store(std::string_view name, std::string_view secret) {
    std::lock_guard lock(guard);
    if (!backend || !valid(name) || secret.find('\0') != std::string_view::npos) return unavailable();
    Attached a; if (!a.env) return unavailable();
    std::string n(name), v(secret); jstring k = a.env->NewStringUTF(n.c_str()), s = a.env->NewStringUTF(v.c_str());
    jboolean ok = JNI_FALSE;
    if (k && s && !a.env->ExceptionCheck()) ok = a.env->CallBooleanMethod(backend, storeMethod, k, s);
    if (k) a.env->DeleteLocalRef(k); if (s) a.env->DeleteLocalRef(s);
    if (a.env->ExceptionCheck()) { a.env->ExceptionClear(); return unavailable(); }
    return ok ? Status::ok() : Status(unavailable());
}
Status SecureStorage::erase(std::string_view name) {
    std::lock_guard lock(guard);
    if (!backend || !valid(name)) return unavailable();
    Attached a; if (!a.env) return unavailable();
    std::string n(name); jstring k = a.env->NewStringUTF(n.c_str());
    jboolean ok = JNI_FALSE;
    if (k && !a.env->ExceptionCheck()) ok = a.env->CallBooleanMethod(backend, eraseMethod, k);
    if (k) a.env->DeleteLocalRef(k);
    if (a.env->ExceptionCheck()) { a.env->ExceptionClear(); return unavailable(); }
    return ok ? Status::ok() : Status(unavailable());
}
}
