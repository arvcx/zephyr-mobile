# xollvm code obfuscation for the two annotated desktop TUs on Android.
#
# Included from engine/CMakeLists.txt AFTER ZEPHYR_ROOT, ZEPHYR_THIRD_PARTY,
# ZEPHYR_DEPENDENCY_INCLUDES and OPENSSL_ANDROID_ROOT are resolved. It sets
#   ZEPHYR_LICENSE_TU_SOURCE    (Core/License.cpp)
#   ZEPHYR_SECURITY_TU_SOURCE   (Core/SecurityIntegrity.cpp)
# to either the plain .cpp (fallback) or a clang-cl custom-command .o, and
# ZEPHYR_XOLLVM_ACTIVE. CMakeLists.txt feeds those variables to
# zephyr_license (License.cpp) and zephyr_game_probe (SecurityIntegrity.cpp)
# respectively; those are the ONLY targets that compile these TUs (every
# other consumer — zephyr_login_bridge, license_gate_tests, bot_link_probe,
# full_bot_session_probe — links one of those two libraries), so the
# substitution is applied consistently everywhere.
#
# When XOLLVM_CLANG_CL does not exist (or the NDK sysroot/ABI mapping cannot
# be resolved) the variables keep the plain .cpp paths and the build is
# byte-identical to the pre-xollvm build.
#
# Why clang-cl and not clang++: the xollvm toolchain's clang++.exe hangs on
# exit and does not transform (proven spike). clang-cl.exe applies the
# obf annotations. clang-cl's driver is in MSVC mode, so GCC-style driver
# options must go through -Xclang to reach cc1:
#   -std=c++20  -> -Xclang -std=c++20   (plain -std=c++20 is silently
#                                        ignored as an unknown MSVC option;
#                                        /std:c++20 is dropped entirely for
#                                        non-Windows targets)
#   -O2         -> -Xclang -O2         (plain /O2 is reported unused)
#   -fvisibility=hidden etc. likewise via -Xclang.
# PIC/PIE (-mrelocation-model pic -pic-level 2), unwind tables and
# stack-protector are already cc1 defaults for an Android ELF target, so
# they need no translation. Includes use the /I form (the -I form is
# ignored in cl mode) with libc++ first, per the proven spike recipe.
#
# clang-cl also stamps MSVC `--dependent-lib=libcmt/oldnames` into the
# ELF .deplibs section; LLD then fails the .so link trying to find those
# Windows libraries. The custom command therefore strips .deplibs with
# llvm-objcopy (CMAKE_OBJCOPY from the NDK toolchain) right after compiling.
#
# EH caution: clang-cl defaults to exceptions OFF for ELF targets. The
# normal NDK build has C++ exceptions on, and License.cpp relies on them
# (try/catch around parsing), so -fexceptions/-fcxx-exceptions are passed
# explicitly. Without them the undefined-symbol set loses __cxa_throw,
# __gxx_personality_v0 etc. and throwing paths would abort instead of
# being caught. Flattening/mba/bcf/adec come from the [[clang::annotate]]
# attributes in the sources themselves; they are not touched here.
#
# Flag/include/define fidelity was derived from the existing build trees
# (app/.cxx/**/compile_commands.json entries for License.cpp.o and
# SecurityIntegrity.cpp.o):
#   License.cpp (zephyr_license): -I<src> -I<OPENSSL_ANDROID_ROOT>/include,
#     -DNDEBUG always (target_compile_definitions PRIVATE NDEBUG on
#     zephyr_license), -std=c++20, -fPIC, hidden visibility.
#   SecurityIntegrity.cpp (zephyr_game_probe): -I<src>
#     -I<third_party>/enet/include -I<third_party>/imgui
#     -I<ZEPHYR_DEPENDENCY_INCLUDES>, -DNDEBUG only via the build-type
#     flags (present in Release/RelWithDebInfo entries, absent in Debug).
#   Both: -DANDROID -D_FORTIFY_SOURCE=2, -g (the Android toolchain adds it
#     unconditionally, hence -debug-info-kind=standalone), -O0 in Debug /
#     -O2 otherwise, -ffunction-sections -fdata-sections, and
#     -ffile-prefix-map for ZEPHYR_ROOT and this engine dir.
# The -Wformat/-Werror=format-security and -no-canonical-prefixes flags
# from the normal command are warning/driver cosmetics only and are not
# replicated.
#
# armeabi-v7a stays xollvm-obfuscated via ArmAtomicShim.S: clang-cl/cc1
# rejects -mthumb ("unknown argument") and -target-feature +thumb2/+thumb
# still emits ARM-mode code, which lowers 1-byte CAS in libc++ headers to
# a call to __sync_val_compare_and_swap_1. No NDK library defines that
# symbol for arm (sysroot has no libatomic.a; clang's libatomic.a is a
# 150-byte comment dummy and libclang_rt.builtins-arm-android.a has no
# val_compare symbols -- verified by llvm-nm on hand-compiled objects:
# License.cpp needs only the _1 variant, SecurityIntegrity.cpp none), so
# the bridge target gains the shim's LDREX/STREX implementation when
# xollvm is active on armeabi-v7a (see CMakeLists.txt). An earlier
# plain-compile fallback for armeabi-v7a was removed with the shim.

set(XOLLVM_CLANG_CL "C:/xollvm/bin/clang-cl.exe" CACHE FILEPATH
    "xollvm clang-cl used to obfuscate License.cpp/SecurityIntegrity.cpp on Android; missing file = plain compile")

set(ZEPHYR_LICENSE_TU_SOURCE "${ZEPHYR_ROOT}/src/Core/License.cpp")
set(ZEPHYR_SECURITY_TU_SOURCE "${ZEPHYR_ROOT}/src/Core/SecurityIntegrity.cpp")
set(ZEPHYR_XOLLVM_ACTIVE OFF)

if(EXISTS "${XOLLVM_CLANG_CL}")
    # --- NDK sysroot: reuse whatever the Android toolchain already found,
    # fall back to the pinned NDK 27.2.12479018 install.
    set(_xollvm_sysroot "")
    if(DEFINED ANDROID_SYSROOT_PATH AND EXISTS "${ANDROID_SYSROOT_PATH}/usr/include")
        set(_xollvm_sysroot "${ANDROID_SYSROOT_PATH}")
    else()
        set(_xollvm_host_tag "windows-x86_64")
        if(DEFINED ANDROID_HOST_TAG AND NOT ANDROID_HOST_TAG STREQUAL "")
            set(_xollvm_host_tag "${ANDROID_HOST_TAG}")
        endif()
        set(_xollvm_ndk "")
        if(ANDROID_NDK AND EXISTS "${ANDROID_NDK}/toolchains/llvm/prebuilt/${_xollvm_host_tag}/sysroot/usr/include")
            set(_xollvm_ndk "${ANDROID_NDK}")
        elseif(CMAKE_ANDROID_NDK AND EXISTS "${CMAKE_ANDROID_NDK}/toolchains/llvm/prebuilt/${_xollvm_host_tag}/sysroot/usr/include")
            set(_xollvm_ndk "${CMAKE_ANDROID_NDK}")
        endif()
        if(NOT _xollvm_ndk)
            set(_xollvm_ndk "C:/android/ndk/27.2.12479018")
        endif()
        set(_xollvm_sysroot "${_xollvm_ndk}/toolchains/llvm/prebuilt/${_xollvm_host_tag}/sysroot")
    endif()

    # --- Per-ABI triple + sysroot arch include dir.
    set(_xollvm_triple "")
    set(_xollvm_archdir "")
    if(ANDROID_ABI STREQUAL "arm64-v8a")
        set(_xollvm_triple "aarch64-linux-android")
        set(_xollvm_archdir "aarch64-linux-android")
    elseif(ANDROID_ABI STREQUAL "armeabi-v7a")
        set(_xollvm_triple "arm-linux-androideabi")
        set(_xollvm_archdir "arm-linux-androideabi")
    elseif(ANDROID_ABI STREQUAL "x86_64")
        set(_xollvm_triple "x86_64-linux-android")
        set(_xollvm_archdir "x86_64-linux-android")
    elseif(ANDROID_ABI STREQUAL "x86")
        set(_xollvm_triple "i686-linux-android")
        set(_xollvm_archdir "i686-linux-android")
    endif()

    # Android API level from the toolchain (android-26 in this build).
    set(_xollvm_api 26)
    if(DEFINED ANDROID_PLATFORM AND ANDROID_PLATFORM MATCHES "android-([0-9]+)")
        set(_xollvm_api "${CMAKE_MATCH_1}")
    endif()

    if(_xollvm_triple AND EXISTS "${_xollvm_sysroot}/usr/include/c++/v1"
       AND EXISTS "${_xollvm_sysroot}/usr/include/${_xollvm_archdir}")
        string(REPLACE "\\" "/" _xollvm_sysroot_fwd "${_xollvm_sysroot}")
        string(REPLACE "\\" "/" _zephyr_root_fwd "${ZEPHYR_ROOT}")
        string(REPLACE "\\" "/" _zephyr_engine_fwd "${CMAKE_CURRENT_LIST_DIR}")
        string(REPLACE "\\" "/" _zephyr_third_party_fwd "${ZEPHYR_THIRD_PARTY}")
        string(REPLACE "\\" "/" _openssl_root_fwd "${OPENSSL_ANDROID_ROOT}")
        string(REPLACE "\\" "/" _deps_includes_fwd "${ZEPHYR_DEPENDENCY_INCLUDES}")
        set(_xollvm_objcopy "")
        if(CMAKE_OBJCOPY AND EXISTS "${CMAKE_OBJCOPY}")
            set(_xollvm_objcopy "${CMAKE_OBJCOPY}")
        elseif(EXISTS "${_xollvm_sysroot}/../bin/llvm-objcopy.exe")
            set(_xollvm_objcopy "${_xollvm_sysroot}/../bin/llvm-objcopy.exe")
        endif()

        if(CMAKE_BUILD_TYPE STREQUAL "Debug")
            set(_xollvm_opt "O0")
        elseif(CMAKE_BUILD_TYPE STREQUAL "MinSizeRel")
            set(_xollvm_opt "Os")
        else()
            set(_xollvm_opt "O2")
        endif()

        # cc1-reaching flags shared by both TUs. Sysroot includes come
        # FIRST and in this order (libc++ v1, then C headers, then the
        # arch dir) — that ordering is load-bearing for clang-cl.
        set(_xollvm_common_args
            "--target=${_xollvm_triple}${_xollvm_api}"
            -Xclang -std=c++20
            "-Xclang" "-${_xollvm_opt}"
            -Xclang -debug-info-kind=standalone
            -Xclang -fexceptions
            -Xclang -fcxx-exceptions
            -Xclang -fvisibility=hidden
            -Xclang -fvisibility-inlines-hidden
            -Xclang -ffunction-sections
            -Xclang -fdata-sections
            "-Xclang" "-fdebug-prefix-map=${_zephyr_root_fwd}=."
            "-Xclang" "-fmacro-prefix-map=${_zephyr_root_fwd}=."
            "-Xclang" "-fcoverage-prefix-map=${_zephyr_root_fwd}=."
            "-Xclang" "-fdebug-prefix-map=${_zephyr_engine_fwd}=."
            "-Xclang" "-fmacro-prefix-map=${_zephyr_engine_fwd}=."
            "-Xclang" "-fcoverage-prefix-map=${_zephyr_engine_fwd}=."
            -DANDROID
            -D_FORTIFY_SOURCE=2
            "/I${_xollvm_sysroot_fwd}/usr/include/c++/v1"
            "/I${_xollvm_sysroot_fwd}/usr/include"
            "/I${_xollvm_sysroot_fwd}/usr/include/${_xollvm_archdir}")

        # zephyr_xollvm_object(<src> <tu-name> "<extra -D defines>" "<extra includes>" <out-var>)
        function(zephyr_xollvm_object _src _tu_name _defines _includes _out_var)
            set(_obj "${CMAKE_CURRENT_BINARY_DIR}/xollvm/${_tu_name}.cpp.o")
            set(_clang_args)
            foreach(_def IN LISTS _defines)
                list(APPEND _clang_args "-D${_def}")
            endforeach()
            foreach(_inc IN LISTS _includes)
                list(APPEND _clang_args "/I${_inc}")
            endforeach()
            list(APPEND _clang_args -c "${_src}" -o "${_obj}")
            if(_xollvm_objcopy)
                set(_strip_cmd COMMAND "${_xollvm_objcopy}" --remove-section=.deplibs "${_obj}")
            else()
                set(_strip_cmd)
            endif()
            add_custom_command(
                OUTPUT "${_obj}"
                COMMAND ${CMAKE_COMMAND} -E make_directory "${CMAKE_CURRENT_BINARY_DIR}/xollvm"
                COMMAND "${XOLLVM_CLANG_CL}" ${_xollvm_common_args} ${_clang_args}
                ${_strip_cmd}
                DEPENDS "${_src}"
                        "${CMAKE_CURRENT_LIST_DIR}/CMakeLists.txt"
                        "${CMAKE_CURRENT_LIST_DIR}/XollvmAndroid.cmake"
                COMMENT "xollvm clang-cl: ${_tu_name}.cpp"
                VERBATIM)
            set(${_out_var} "${_obj}" PARENT_SCOPE)
        endfunction()

        # License.cpp: NDEBUG always (zephyr_license compile definition).
        zephyr_xollvm_object(
            "${ZEPHYR_ROOT}/src/Core/License.cpp" "License"
            "NDEBUG"
            "${_zephyr_root_fwd}/src;${_openssl_root_fwd}/include"
            _xollvm_license_obj)
        set(ZEPHYR_LICENSE_TU_SOURCE "${_xollvm_license_obj}")

        # SecurityIntegrity.cpp: NDEBUG only from the build-type flags.
        set(_xollvm_security_defines "")
        if(CMAKE_BUILD_TYPE STREQUAL "Release" OR CMAKE_BUILD_TYPE STREQUAL "RelWithDebInfo" OR CMAKE_BUILD_TYPE STREQUAL "MinSizeRel")
            set(_xollvm_security_defines "NDEBUG")
        endif()
        zephyr_xollvm_object(
            "${ZEPHYR_ROOT}/src/Core/SecurityIntegrity.cpp" "SecurityIntegrity"
            "${_xollvm_security_defines}"
            "${_zephyr_root_fwd}/src;${_zephyr_third_party_fwd}/enet/include;${_zephyr_third_party_fwd}/imgui;${_deps_includes_fwd}"
            _xollvm_security_obj)
        set(ZEPHYR_SECURITY_TU_SOURCE "${_xollvm_security_obj}")

        set(ZEPHYR_XOLLVM_ACTIVE ON)
        message(STATUS "Zephyr xollvm: ACTIVE (${XOLLVM_CLANG_CL}, target ${_xollvm_triple}${_xollvm_api}, sysroot ${_xollvm_sysroot_fwd}) for License.cpp + SecurityIntegrity.cpp")
        if(ANDROID_ABI STREQUAL "armeabi-v7a")
            # ArmAtomicShim.S (added to zephyr_login_bridge in
            # CMakeLists.txt under the same guard) needs the ASM language;
            # enabling it here keeps the shim buildable with the NDK
            # clang integrated assembler the toolchain already selects.
            enable_language(ASM)
        endif()
    else()
        message(WARNING "Zephyr xollvm: clang-cl exists at ${XOLLVM_CLANG_CL} but no usable NDK sysroot/ABI mapping for ANDROID_ABI='${ANDROID_ABI}' (sysroot '${_xollvm_sysroot}'); falling back to the plain compile")
    endif()
endif()
