# A plugin without an editor that uses what most ports don't: a sidechain that is off by default, a second output, MIDI output,
# the tempo, and programs. tools/buses-check.mjs compares what comes out with what has to.
cmake_minimum_required(VERSION 3.25)
project(juce-buses VERSION 1.0.0 LANGUAGES C CXX ASM)

set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)
set(CMAKE_EXPORT_COMPILE_COMMANDS ON)
set(CIRCUIT_FORGE "${CMAKE_CURRENT_LIST_DIR}/../../.." CACHE PATH "circuit-forge checkout")
set(CIRCUIT_FORGE_JUCE_DEFINITIONS
    JucePlugin_Name="Buses" JucePlugin_Desc="Buses" JucePlugin_Manufacturer="circuit-forge" JucePlugin_VersionString="1.0.0"
    JucePlugin_IsSynth=0 JucePlugin_WantsMidiInput=1 JucePlugin_ProducesMidiOutput=1 JucePlugin_IsMidiEffect=0
    JucePlugin_EditorRequiresKeyboardFocus=0)
include("${CIRCUIT_FORGE}/cmake/circuit-forge-juce.cmake")

add_executable(buses_module module.cpp "${CIRCUIT_FORGE}/modules/wclap_juce/plugin.cpp")
target_link_libraries(buses_module PRIVATE circuit_forge_juce)
target_compile_definitions(buses_module PRIVATE JUCE_WEBCLAP_PROGRAMS=1)
circuit_forge_module(buses_module BUNDLE "${CMAKE_BINARY_DIR}/juce-buses.wclap")
