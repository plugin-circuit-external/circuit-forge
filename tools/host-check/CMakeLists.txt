# host-check: loads every plugin of a WCLAP through a wclap-bridge checkout, public API only. Built against upstream
# WebCLAP/wclap-bridge it proves that a bundle doesn't depend on our fork.
#   cmake -S tools/host-check -B <build> -G Ninja -DWCLAP_BRIDGE=<wclap-bridge checkout with submodules>
cmake_minimum_required(VERSION 3.28)
project(host-check LANGUAGES C CXX)
set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_EXPORT_COMPILE_COMMANDS ON)
set(WCLAP_BRIDGE "" CACHE PATH "wclap-bridge checkout")
add_subdirectory("${WCLAP_BRIDGE}" wclap-bridge)
find_package(Threads REQUIRED)
add_executable(host-check main.cpp)
target_link_libraries(host-check PRIVATE wclap-bridge Threads::Threads)
file(READ "${WCLAP_BRIDGE}/include/wclap-bridge.h" _bridge_api)
if (_bridge_api MATCHES "wclap_audio_skipped_blocks")
    target_compile_definitions(host-check PRIVATE HOST_CHECK_SKIPPED_BLOCKS)
endif()
