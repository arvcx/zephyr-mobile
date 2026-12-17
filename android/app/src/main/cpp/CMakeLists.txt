cmake_minimum_required(VERSION 3.22)
project(zephyr_android LANGUAGES C CXX)
set(ZEPHYR_ROOT "${CMAKE_CURRENT_LIST_DIR}/../../../../../desktop")
set(ZEPHYR_THIRD_PARTY "${CMAKE_CURRENT_LIST_DIR}/../../../../../third_party")
add_library(zephyr_protocol STATIC
    "${ZEPHYR_ROOT}/src/Core/Error.cpp"
    "${ZEPHYR_ROOT}/src/Core/Encoding.cpp"
    "${ZEPHYR_ROOT}/src/Protocol/PacketTypes.cpp"
    "${ZEPHYR_ROOT}/src/Protocol/Serialization.cpp"
    "${ZEPHYR_ROOT}/src/Protocol/Variant.cpp"
    "${ZEPHYR_ROOT}/src/Protocol/VariantList.cpp"
    "${ZEPHYR_ROOT}/src/Protocol/GamePacket.cpp"
    "${ZEPHYR_ROOT}/src/Protocol/GameUpdatePacket.cpp")
target_include_directories(zephyr_protocol PUBLIC "${ZEPHYR_ROOT}/src")
target_compile_features(zephyr_protocol PUBLIC cxx_std_20)
set_target_properties(zephyr_protocol PROPERTIES POSITION_INDEPENDENT_CODE ON)
if(ANDROID)
    target_link_libraries(zephyr_protocol PUBLIC z)
    add_library(zephyr_enet STATIC
        "${ZEPHYR_THIRD_PARTY}/enet/callbacks.c"
        "${ZEPHYR_THIRD_PARTY}/enet/compress.c"
        "${ZEPHYR_THIRD_PARTY}/enet/host.c"
        "${ZEPHYR_THIRD_PARTY}/enet/list.c"
        "${ZEPHYR_THIRD_PARTY}/enet/packet.c"
        "${ZEPHYR_THIRD_PARTY}/enet/peer.c"
        "${ZEPHYR_THIRD_PARTY}/enet/protocol.c"
        "${ZEPHYR_THIRD_PARTY}/enet/unix.c")
    target_include_directories(zephyr_enet PUBLIC "${ZEPHYR_THIRD_PARTY}/enet/include")
    target_compile_definitions(zephyr_enet PRIVATE HAS_FCNTL=1 HAS_POLL=1 HAS_GETADDRINFO=1 HAS_GETNAMEINFO=1 HAS_INET_PTON=1 HAS_INET_NTOP=1 HAS_MSGHDR_FLAGS=1 HAS_SOCKLEN_T=1)
    set_target_properties(zephyr_enet PROPERTIES POSITION_INDEPENDENT_CODE ON)
    add_library(zephyr_network STATIC NetworkUtilsAndroid.cpp
        "${ZEPHYR_ROOT}/src/Network/EnetSocket.cpp"
        "${ZEPHYR_ROOT}/src/Network/Reactor.cpp"
        "${ZEPHYR_ROOT}/src/Core/Logger.cpp"
        "${ZEPHYR_ROOT}/src/Network/Socks5UdpRelay.cpp"
        "${ZEPHYR_ROOT}/src/Network/TcpSocket.cpp"
        "${ZEPHYR_ROOT}/src/Network/Socks5.cpp")
    target_include_directories(zephyr_network PUBLIC "${ZEPHYR_ROOT}/src")
    target_compile_features(zephyr_network PUBLIC cxx_std_20)
    set_target_properties(zephyr_network PROPERTIES POSITION_INDEPENDENT_CODE ON)
    target_link_libraries(zephyr_network PUBLIC zephyr_protocol zephyr_enet)
    add_executable(network_socket_tests EXCLUDE_FROM_ALL network_socket_tests.cpp)
    target_link_libraries(network_socket_tests PRIVATE zephyr_network)
    add_library(zephyr_mobile SHARED native_bridge.cpp)
    target_link_libraries(zephyr_mobile PRIVATE zephyr_network)
    target_link_options(zephyr_mobile PRIVATE "-Wl,--version-script=${CMAKE_CURRENT_LIST_DIR}/../../../../engine/exports.map")
    if(ZEPHYR_ENABLE_HEADLESS_LOGIN_PROBE)
        add_subdirectory("${CMAKE_CURRENT_LIST_DIR}/../../../../engine" "${CMAKE_CURRENT_BINARY_DIR}/login_engine")
    endif()
    # No build-machine paths in the binary (asserts/__FILE__ leak them otherwise).
    get_filename_component(ZEPHYR_ROOT_ABS "${ZEPHYR_ROOT}" ABSOLUTE)
    foreach(t zephyr_protocol zephyr_enet zephyr_network zephyr_mobile)
        if(TARGET ${t})
            target_compile_options(${t} PRIVATE "-ffile-prefix-map=${ZEPHYR_ROOT_ABS}=." "-ffile-prefix-map=${CMAKE_CURRENT_LIST_DIR}=.")
        endif()
    endforeach()
else()
    find_package(ZLIB REQUIRED)
    target_link_libraries(zephyr_protocol PUBLIC ZLIB::ZLIB)
    enable_testing()
    add_executable(protocol_tests "${ZEPHYR_ROOT}/tests/ProtocolTests.cpp")
    target_include_directories(protocol_tests PRIVATE "${ZEPHYR_ROOT}/tests")
    target_link_libraries(protocol_tests PRIVATE zephyr_protocol)
    add_test(NAME protocol_tests COMMAND protocol_tests)
endif()
