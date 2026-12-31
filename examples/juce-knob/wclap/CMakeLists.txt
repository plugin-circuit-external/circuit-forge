# One knob, with everything a JUCE port's editor needs from the kit. tools/web-check/together.mjs turns it while a state loads.
cmake_minimum_required(VERSION 3.25)
project(juce-knob VERSION 1.0.0 LANGUAGES C CXX ASM)

set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)
set(CMAKE_EXPORT_COMPILE_COMMANDS ON)
set(CIRCUIT_FORGE "${CMAKE_CURRENT_LIST_DIR}/../../.." CACHE PATH "circuit-forge checkout")
set(CIRCUIT_FORGE_JUCE_DEFINITIONS
    JucePlugin_Name="Knob" JucePlugin_Desc="Knob" JucePlugin_Manufacturer="circuit-forge" JucePlugin_VersionString="1.0.0"
    JucePlugin_IsSynth=0 JucePlugin_WantsMidiInput=0 JucePlugin_ProducesMidiOutput=0 JucePlugin_IsMidiEffect=0
    JucePlugin_EditorRequiresKeyboardFocus=0)
include("${CIRCUIT_FORGE}/cmake/circuit-forge-juce.cmake")

set(BUNDLE "${CMAKE_BINARY_DIR}/juce-knob.wclap")

if(CIRCUIT_FORGE_VARIANT STREQUAL "editor")
    circuit_forge_binary_data(WEB_FONTS WebFonts "${CIRCUIT_FORGE}/.toolchains/fonts/DejaVuSans.ttf")
    add_executable(knob_editor editor.cpp ${WEB_FONTS})
    target_include_directories(knob_editor PRIVATE "${CMAKE_CURRENT_BINARY_DIR}/generated")
    target_link_libraries(knob_editor PRIVATE circuit_forge_juce)
    circuit_forge_editor(knob_editor BUNDLE "${BUNDLE}" PAGE "${CMAKE_CURRENT_LIST_DIR}/index.html")
else()
    add_executable(knob_module module.cpp "${CIRCUIT_FORGE}/modules/wclap_juce/plugin.cpp")
    target_link_libraries(knob_module PRIVATE circuit_forge_juce)
    circuit_forge_module(knob_module BUNDLE "${BUNDLE}")
endif()
