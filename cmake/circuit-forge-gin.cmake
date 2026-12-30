# JUCE plugins on Roland Rabien's Gin (SocaLabs' synthesizers), see docs/gin.md. Before including this file set
#
#   CIRCUIT_FORGE_GIN            the plugin's own checkout of Gin
#   CIRCUIT_FORGE_GIN_NAME       the plugin's name, also that of its folder for presets
#   CIRCUIT_FORGE_GIN_PROCESSOR  the class of its processor, declared in PluginProcessor.h
#
#   circuit_forge_gin_module(<target> BUNDLE <dir> ID <CLAP id> DESCRIPTION <text> FEATURE <third CLAP feature> SIZE <width> <height>)
#   circuit_forge_gin_editor(<target> BUNDLE <dir> [PRESETS <file>...] [LAYOUTS <file>...])
#       <target> holds the plugin's sources, for the editor also PluginEditor.cpp. PRESETS are the original's factory presets, LAYOUTS the
#       JSON files its gin::LayoutSupport asks for.

set(CIRCUIT_FORGE_JUCE_DEFINITIONS
    JucePlugin_Name="${CIRCUIT_FORGE_GIN_NAME}" JucePlugin_Desc="${CIRCUIT_FORGE_GIN_NAME}" JucePlugin_Manufacturer="SocaLabs"
    JucePlugin_ManufacturerWebsite="https://socalabs.com/" JucePlugin_VersionString="${PROJECT_VERSION}" JucePlugin_IsSynth=1
    JucePlugin_WantsMidiInput=1 JucePlugin_ProducesMidiOutput=0 JucePlugin_IsMidiEffect=0 JucePlugin_EditorRequiresKeyboardFocus=1)
include("${CMAKE_CURRENT_LIST_DIR}/circuit-forge-juce.cmake")

set(_wclap_gin "${CIRCUIT_FORGE_ROOT}/modules/wclap_gin")

function(_circuit_forge_gin_common target)
    target_sources(${target} PRIVATE "${_wclap_gin}/gin/gin.cpp")
    target_include_directories(${target} PRIVATE "${_wclap_gin}" "${CIRCUIT_FORGE_GIN}/modules")
    target_compile_definitions(${target} PRIVATE GIN_PROCESSOR=${CIRCUIT_FORGE_GIN_PROCESSOR} GIN_PROCESSOR_HEADER="PluginProcessor.h")
    target_compile_options(${target} PRIVATE -w)
    target_link_libraries(${target} PRIVATE circuit_forge_juce)
endfunction()

function(circuit_forge_gin_module target)
    cmake_parse_arguments(ARG "" "BUNDLE;ID;DESCRIPTION;FEATURE" "SIZE" ${ARGN})
    list(GET ARG_SIZE 0 width)
    list(GET ARG_SIZE 1 height)
    target_sources(${target} PRIVATE "${_wclap_gin}/module.cpp" "${CIRCUIT_FORGE_ROOT}/modules/wclap_juce/plugin.cpp")
    target_compile_definitions(${target} PRIVATE GIN_HEADLESS=1 GIN_ID="${ARG_ID}" GIN_DESCRIPTION="${ARG_DESCRIPTION}"
        GIN_FEATURE="${ARG_FEATURE}" GIN_WIDTH=${width} GIN_HEIGHT=${height})
    _circuit_forge_gin_common(${target})
    circuit_forge_module(${target} BUNDLE "${ARG_BUNDLE}")
endfunction()

function(circuit_forge_gin_editor target)
    cmake_parse_arguments(ARG "" "BUNDLE" "PRESETS;LAYOUTS" ${ARGN})
    circuit_forge_binary_data(fonts WebFonts "${CIRCUIT_FORGE_ROOT}/.toolchains/fonts/DejaVuSans.ttf")
    target_sources(${target} PRIVATE "${_wclap_gin}/editor.cpp" ${fonts})
    target_include_directories(${target} PRIVATE "${CMAKE_CURRENT_BINARY_DIR}/generated")
    _circuit_forge_gin_common(${target})
    if(ARG_LAYOUTS)
        circuit_forge_binary_data(layouts BinaryData ${ARG_LAYOUTS})
        target_sources(${target} PRIVATE "${_wclap_gin}/gin/parser.cpp" ${layouts})
        target_compile_definitions(${target} PRIVATE GIN_LAYOUTS=1)
    endif()
    # Where the original's Linux package puts them
    foreach(preset IN LISTS ARG_PRESETS)
        get_filename_component(name "${preset}" NAME)
        target_link_options(${target} PRIVATE "SHELL:--embed-file \"${preset}@/usr/share/SocaLabs/${CIRCUIT_FORGE_GIN_NAME}/Presets/${name}\"")
    endforeach()
    set_property(TARGET ${target} APPEND PROPERTY LINK_DEPENDS ${ARG_PRESETS})
    set(GIN_TITLE "${CIRCUIT_FORGE_GIN_NAME}")
    configure_file("${_wclap_gin}/page/index.html.in" "${CMAKE_CURRENT_BINARY_DIR}/page/index.html" @ONLY)
    circuit_forge_editor(${target} BUNDLE "${ARG_BUNDLE}" PAGE "${CMAKE_CURRENT_BINARY_DIR}/page/index.html")
endfunction()
