#pragma once
#include <jni.h>
namespace zephyr::android {
// Call once with an EngineSecretStore instance, before constructing bots.
// Holds a process-lifetime global reference; subsequent calls fail.
bool initializeSecureStorage(JNIEnv* env, jobject store) noexcept;
}
