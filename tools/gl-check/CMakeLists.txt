# A small editor that uses everything modules/wclap_juce's OpenGL support promises. check.mjs opens it in browsers.
cmake_minimum_required(VERSION 3.25)
project(gl-check VERSION 1.0 LANGUAGES C CXX)
set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_EXTENSIONS OFF)
set(CMAKE_EXPORT_COMPILE_COMMANDS ON)
include("${CMAKE_CURRENT_LIST_DIR}/../../cmake/circuit-forge-juce.cmake")

add_executable(gl_check editor.cpp)
circuit_forge_opengl(gl_check)
circuit_forge_editor(gl_check BUNDLE "${CMAKE_BINARY_DIR}/bundle" PAGE "${CMAKE_CURRENT_LIST_DIR}/index.html")
