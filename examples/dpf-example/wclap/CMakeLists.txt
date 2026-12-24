# A plain DPF plugin as a WCLAP. Built twice by scripts/build-port.sh: with the wasi-sdk toolchain for the module and
# with Emscripten for the editor.
cmake_minimum_required(VERSION 3.25)
project(dpf-example VERSION 1.0.0 LANGUAGES C CXX ASM)

set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_EXPORT_COMPILE_COMMANDS ON)
set(CIRCUIT_FORGE "${CMAKE_CURRENT_LIST_DIR}/../../.." CACHE PATH "circuit-forge checkout")

set(SRC "${CMAKE_CURRENT_LIST_DIR}/../src")
set(CIRCUIT_FORGE_DPF "$ENV{DPF}") # a plugin has its own: "${CMAKE_CURRENT_LIST_DIR}/../dpf"
include("${CIRCUIT_FORGE}/cmake/circuit-forge-dpf.cmake")

set(BUNDLE "${CMAKE_BINARY_DIR}/dpf-example.wclap")
if(EMSCRIPTEN)
    add_executable(example_editor "${SRC}/UI.cpp")
    circuit_forge_dpf_editor(example_editor BUNDLE "${BUNDLE}" INFO "${SRC}")
else()
    add_executable(example_module "${SRC}/Plugin.cpp")
    target_compile_definitions(example_module PRIVATE WCLAP_DPF_VERSION="${PROJECT_VERSION}"
        WCLAP_DPF_DESCRIPTION="Shows and tests circuit-forge's DPF support")
    circuit_forge_dpf_module(example_module BUNDLE "${BUNDLE}" INFO "${SRC}")
endif()
