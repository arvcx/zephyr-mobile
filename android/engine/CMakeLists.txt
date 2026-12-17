cmake_minimum_required(VERSION 3.22)
project(zephyr_engine_android_probe LANGUAGES C CXX)
get_filename_component(ZEPHYR_ROOT "${CMAKE_CURRENT_LIST_DIR}/../../desktop" ABSOLUTE)
get_filename_component(ZEPHYR_THIRD_PARTY "${ZEPHYR_ROOT}/../third_party" ABSOLUTE)
set(CMAKE_CXX_VISIBILITY_PRESET hidden)
set(CMAKE_C_VISIBILITY_PRESET hidden)
set(CMAKE_VISIBILITY_INLINES_HIDDEN ON)
set(ZEPHYR_DEPENDENCY_INCLUDES "" CACHE PATH "Headers for OpenSSL and Lua; use Android-built dependencies for production")
if(NOT ZEPHYR_DEPENDENCY_INCLUDES)
    # Per-ABI vcpkg roots (C:/android/zephyr-vcpkg/<triplet>): OpenSSL/Lua are
    # built per ABI there. Gradle passes an explicit root only for single-ABI
    # developer builds (-PzephyrAndroidDeps=...); multi-ABI builds land here.
    if(ANDROID_ABI STREQUAL "armeabi-v7a")
        set(ZEPHYR_DEPENDENCY_INCLUDES "C:/android/zephyr-vcpkg/armeabi-v7a-android26/include")
    elseif(ANDROID_ABI STREQUAL "x86_64")
        set(ZEPHYR_DEPENDENCY_INCLUDES "C:/android/zephyr-vcpkg/x64-android/include")
    else()
        set(ZEPHYR_DEPENDENCY_INCLUDES "C:/android/zephyr-vcpkg/arm64-android26/include")
    endif()
endif()
add_library(zephyr_login_objects OBJECT
    "${ZEPHYR_ROOT}/src/Game/Net/GrowtopiaLogin.cpp"
    "${ZEPHYR_ROOT}/src/Game/Net/ClientIdentityProfile.cpp"
    "${ZEPHYR_ROOT}/src/Bot/BotConnection.cpp"
    "${ZEPHYR_ROOT}/src/Bot/GrowtopiaAuthenticator.cpp"
    "${ZEPHYR_ROOT}/src/Bot/LoginGate.cpp"
    "${ZEPHYR_ROOT}/src/Bot/ProviderToken.cpp"
    "${ZEPHYR_ROOT}/src/Bot/BotState.cpp"
)
target_compile_features(zephyr_login_objects PUBLIC cxx_std_20)
set_target_properties(zephyr_login_objects PROPERTIES POSITION_INDEPENDENT_CODE ON)
target_include_directories(zephyr_login_objects PRIVATE
    "${ZEPHYR_ROOT}/src"
    "${ZEPHYR_THIRD_PARTY}/enet/include"
    "${ZEPHYR_THIRD_PARTY}/imgui"
    "${ZEPHYR_DEPENDENCY_INCLUDES}"
)
file(GLOB BOT_SOURCES CONFIGURE_DEPENDS
    "${ZEPHYR_ROOT}/src/Bot/*.cpp"
    "${ZEPHYR_ROOT}/src/Bot/Automation/*.cpp"
    "${ZEPHYR_ROOT}/src/Bot/Farming/*.cpp"
    "${ZEPHYR_ROOT}/src/Bot/Pathfinding/*.cpp"
    "${ZEPHYR_ROOT}/src/Bot/World/*.cpp"
    "${ZEPHYR_ROOT}/src/Game/Inventory/*.cpp"
    "${ZEPHYR_ROOT}/src/Game/Items/*.cpp"
    "${ZEPHYR_ROOT}/src/Game/Net/*.cpp"
    "${ZEPHYR_ROOT}/src/Game/Players/*.cpp"
    "${ZEPHYR_ROOT}/src/Game/Text/*.cpp"
    "${ZEPHYR_ROOT}/src/Game/World/*.cpp"
    # WorldView sprite math + RTTEX types (bitmap decode itself is Kotlin-side
    # on Android; these give the snapshot builder the PC's exact rects).
    "${ZEPHYR_ROOT}/src/Game/Render/SpriteAtlas.cpp"
    "${ZEPHYR_ROOT}/src/Game/Render/Rttex.cpp")
# The scripting layer is the same Lua implementation the desktop client runs.
# It has no ImGui and no Windows dependency; the only external requirement is
# the Lua static library beside the dependency headers.
file(GLOB SCRIPT_SOURCES CONFIGURE_DEPENDS
    "${ZEPHYR_ROOT}/src/Scripting/*.cpp"
    "${ZEPHYR_ROOT}/src/Scripting/Bindings/*.cpp")
get_filename_component(ZEPHYR_DEPENDENCY_LIB_DIR "${ZEPHYR_DEPENDENCY_INCLUDES}/../lib" ABSOLUTE)
set(ZEPHYR_LUA_LIB "${ZEPHYR_DEPENDENCY_LIB_DIR}/liblua.a")
add_library(zephyr_game_objects OBJECT ${BOT_SOURCES})
target_compile_features(zephyr_game_objects PUBLIC cxx_std_20)
target_include_directories(zephyr_game_objects PRIVATE
    "${ZEPHYR_ROOT}/src"
    "${ZEPHYR_THIRD_PARTY}/enet/include"
    "${ZEPHYR_THIRD_PARTY}/imgui"
    "${ZEPHYR_DEPENDENCY_INCLUDES}")

# Real login link probe, separate from the APK until every dependency is available.
if(NOT DEFINED OPENSSL_ANDROID_ROOT OR OPENSSL_ANDROID_ROOT STREQUAL "")
    if(ANDROID_ABI STREQUAL "armeabi-v7a")
        set(OPENSSL_ANDROID_ROOT "C:/android/zephyr-vcpkg/armeabi-v7a-android26")
    elseif(ANDROID_ABI STREQUAL "x86_64")
        set(OPENSSL_ANDROID_ROOT "C:/android/zephyr-vcpkg/x64-android")
    else()
        set(OPENSSL_ANDROID_ROOT "C:/android/zephyr-vcpkg/arm64-android26")
    endif()
endif()
# Optional xollvm obfuscation of the two annotated TUs (License.cpp in
# zephyr_license below, SecurityIntegrity.cpp in zephyr_game_probe below).
# Sets ZEPHYR_LICENSE_TU_SOURCE / ZEPHYR_SECURITY_TU_SOURCE to a clang-cl
# custom-command object when XOLLVM_CLANG_CL exists, else the plain .cpp.
include("${CMAKE_CURRENT_LIST_DIR}/XollvmAndroid.cmake")
if(NOT TARGET zephyr_network)
    add_subdirectory("${ZEPHYR_ROOT}/android/app/src/main/cpp" android_network)
endif()
target_sources(zephyr_network PRIVATE
    "${ZEPHYR_ROOT}/src/Network/TlsSocket.cpp"
    "${ZEPHYR_ROOT}/src/Network/HttpClient.cpp"
    "${ZEPHYR_ROOT}/src/Network/CookieJar.cpp"
    "${ZEPHYR_ROOT}/src/Network/LicenseClient.cpp"
    "${ZEPHYR_ROOT}/src/Network/ENetEventWrapper.cpp"
    "${ZEPHYR_ROOT}/src/Protocol/Crypto.cpp"
    "${ZEPHYR_ROOT}/src/Core/Json.cpp"
    "${ZEPHYR_ROOT}/src/Core/EventBus.cpp")
target_include_directories(zephyr_network PRIVATE "${OPENSSL_ANDROID_ROOT}/include")
target_link_libraries(zephyr_network PUBLIC "${OPENSSL_ANDROID_ROOT}/lib/libssl.a" "${OPENSSL_ANDROID_ROOT}/lib/libcrypto.a" dl)
add_library(zephyr_license STATIC ${ZEPHYR_LICENSE_TU_SOURCE} "${ZEPHYR_ROOT}/src/Core/Features.cpp")
target_include_directories(zephyr_license PRIVATE "${ZEPHYR_ROOT}/src" "${OPENSSL_ANDROID_ROOT}/include")
target_compile_features(zephyr_license PRIVATE cxx_std_20)
target_compile_definitions(zephyr_license PRIVATE NDEBUG)
set_target_properties(zephyr_license PROPERTIES POSITION_INDEPENDENT_CODE ON)
add_executable(license_url_tests EXCLUDE_FROM_ALL license_url_tests.cpp)
target_compile_features(license_url_tests PRIVATE cxx_std_20)
add_executable(tls_socket_tests EXCLUDE_FROM_ALL "${CMAKE_CURRENT_LIST_DIR}/../app/src/main/cpp/tls_socket_tests.cpp")
target_include_directories(tls_socket_tests PRIVATE "${ZEPHYR_ROOT}/src" "${OPENSSL_ANDROID_ROOT}/include")
target_compile_features(tls_socket_tests PRIVATE cxx_std_20)
target_link_libraries(tls_socket_tests PRIVATE zephyr_network)
add_executable(license_gate_tests EXCLUDE_FROM_ALL license_gate_tests.cpp)
target_include_directories(license_gate_tests PRIVATE "${ZEPHYR_ROOT}/src")
target_compile_features(license_gate_tests PRIVATE cxx_std_20)
target_link_libraries(license_gate_tests PRIVATE zephyr_license zephyr_network)
target_link_options(license_gate_tests PRIVATE -Wl,--gc-sections)
add_executable(login_link_probe login_link_probe.cpp $<TARGET_OBJECTS:zephyr_login_objects>
    "${ZEPHYR_ROOT}/src/Bot/Bot.cpp"
    "${ZEPHYR_ROOT}/src/Game/Players/Player.cpp"
    "${ZEPHYR_ROOT}/src/Core/Update.cpp")
target_include_directories(login_link_probe PRIVATE "${ZEPHYR_ROOT}/src" "${ZEPHYR_THIRD_PARTY}/enet/include" "${ZEPHYR_THIRD_PARTY}/imgui" "${ZEPHYR_DEPENDENCY_INCLUDES}")
target_compile_features(login_link_probe PRIVATE cxx_std_20)
target_link_libraries(login_link_probe PRIVATE zephyr_network)
target_link_options(login_link_probe PRIVATE -Wl,--gc-sections)

# This executable is a link probe only; it is not packaged into the APK.
add_library(zephyr_game_probe STATIC EXCLUDE_FROM_ALL ${BOT_SOURCES} ${SCRIPT_SOURCES}
    "${ZEPHYR_ROOT}/src/Core/Config.cpp"
    ${ZEPHYR_SECURITY_TU_SOURCE}
    "${ZEPHYR_ROOT}/src/Core/TaskManager.cpp")
target_compile_features(zephyr_game_probe PRIVATE cxx_std_20)
set_target_properties(zephyr_game_probe PROPERTIES POSITION_INDEPENDENT_CODE ON)
target_include_directories(zephyr_game_probe PRIVATE "${ZEPHYR_ROOT}/src"
    "${ZEPHYR_THIRD_PARTY}/enet/include" "${ZEPHYR_THIRD_PARTY}/imgui"
    "${ZEPHYR_DEPENDENCY_INCLUDES}")
add_executable(bot_link_probe EXCLUDE_FROM_ALL bot_link_probe.cpp bot_probe_storage.cpp "${ZEPHYR_ROOT}/src/Core/Update.cpp")
target_compile_features(bot_link_probe PRIVATE cxx_std_20)
target_include_directories(bot_link_probe PRIVATE "${ZEPHYR_ROOT}/src"
    "${ZEPHYR_THIRD_PARTY}/enet/include" "${ZEPHYR_THIRD_PARTY}/imgui"
    "${ZEPHYR_DEPENDENCY_INCLUDES}")
target_link_libraries(bot_link_probe PRIVATE zephyr_game_probe zephyr_license zephyr_network "${ZEPHYR_LUA_LIB}")
target_link_options(bot_link_probe PRIVATE -Wl,--gc-sections -Wl,--no-undefined)

option(ZEPHYR_ENABLE_HEADLESS_LOGIN_PROBE "Build experimental login bridge; never ship" OFF)
option(ZEPHYR_FULL_BOT_PROBE "Use the full Android bot engine in the experimental bridge" OFF)
if(ZEPHYR_ENABLE_HEADLESS_LOGIN_PROBE)
if(ZEPHYR_FULL_BOT_PROBE)
    add_library(zephyr_login_bridge SHARED NativeLogin.cpp FullBotSession.cpp ScriptHost.cpp AndroidStorage.cpp
        AndroidSecureStorage.cpp "${ZEPHYR_ROOT}/src/Core/Update.cpp")
    target_compile_definitions(zephyr_login_bridge PRIVATE ZEPHYR_HEADLESS_LOGIN_PROBE=1 ZEPHYR_FULL_BOT_PROBE=1)
    target_link_libraries(zephyr_login_bridge PRIVATE zephyr_game_probe zephyr_license zephyr_network android z "${ZEPHYR_LUA_LIB}")
else()
    add_library(zephyr_login_bridge SHARED NativeLogin.cpp $<TARGET_OBJECTS:zephyr_login_objects>
        "${ZEPHYR_ROOT}/src/Bot/Bot.cpp" "${ZEPHYR_ROOT}/src/Game/Players/Player.cpp"
        "${ZEPHYR_ROOT}/src/Core/Update.cpp")
    target_compile_definitions(zephyr_login_bridge PRIVATE ZEPHYR_HEADLESS_LOGIN_PROBE=1)
    target_link_libraries(zephyr_login_bridge PRIVATE zephyr_license zephyr_network)
endif()
if(ZEPHYR_XOLLVM_ACTIVE AND ANDROID_ABI STREQUAL "armeabi-v7a")
    # clang-cl's ARM-mode License.o calls __sync_val_compare_and_swap_1,
    # which no NDK arm library defines; the shim (ASM enabled in
    # XollvmAndroid.cmake under the same xollvm+armeabi guard) provides
    # it. Guarded so the clang-cl-absent plain build is unchanged.
    target_sources(zephyr_login_bridge PRIVATE "${CMAKE_CURRENT_LIST_DIR}/ArmAtomicShim.S")
endif()
target_include_directories(zephyr_login_bridge PRIVATE "${ZEPHYR_ROOT}/src" "${ZEPHYR_THIRD_PARTY}/enet/include" "${ZEPHYR_THIRD_PARTY}/imgui" "${ZEPHYR_DEPENDENCY_INCLUDES}")
target_compile_features(zephyr_login_bridge PRIVATE cxx_std_20)
target_link_options(zephyr_login_bridge PRIVATE -Wl,--gc-sections -Wl,--no-undefined)
# Export only JNI entry points: everything else (engine, OpenSSL, Lua) stays
# local to the .so instead of advertising ~10k reverse-engineering signposts.
target_link_options(zephyr_login_bridge PRIVATE "-Wl,--version-script=${CMAKE_CURRENT_LIST_DIR}/exports.map")
# Beta hardening: no source/build-tree paths baked into the binary (asserts
# and __FILE__ would otherwise leak the developer's directory layout).
foreach(t zephyr_login_objects zephyr_game_objects zephyr_game_probe zephyr_license zephyr_login_bridge)
    if(TARGET ${t})
        target_compile_options(${t} PRIVATE "-ffile-prefix-map=${ZEPHYR_ROOT}=." "-ffile-prefix-map=${CMAKE_CURRENT_LIST_DIR}=.")
    endif()
endforeach()
endif()

# Full engine + Android storage link probe only; never packaged into the APK.
add_executable(full_bot_session_probe EXCLUDE_FROM_ALL
    full_bot_session_probe.cpp FullBotSession.cpp AndroidStorage.cpp AndroidSecureStorage.cpp
    "${ZEPHYR_ROOT}/src/Core/Update.cpp")
target_compile_features(full_bot_session_probe PRIVATE cxx_std_20)
target_include_directories(full_bot_session_probe PRIVATE "${ZEPHYR_ROOT}/src"
    "${ZEPHYR_THIRD_PARTY}/enet/include" "${ZEPHYR_THIRD_PARTY}/imgui"
    "${ZEPHYR_DEPENDENCY_INCLUDES}")
target_link_libraries(full_bot_session_probe PRIVATE zephyr_game_probe zephyr_license zephyr_network)
target_link_options(full_bot_session_probe PRIVATE -Wl,--gc-sections -Wl,--no-undefined)

