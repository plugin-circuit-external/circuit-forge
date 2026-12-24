# JUCE 8 for WebAssembly. Set CIRCUIT_FORGE_JUCE_DEFINITIONS (the port's JucePlugin_* values) before including it.
# Target circuit_forge_juce: every JUCE module a plugin and its editor use, for the variant being configured.

include("${CMAKE_CURRENT_LIST_DIR}/circuit-forge.cmake")

set(CIRCUIT_FORGE_JUCE "${CIRCUIT_FORGE_ROOT}/.toolchains/juce-8.0.18" CACHE PATH "JUCE with patches/juce-8.0.18-wclap.patch applied")
set(_juce "${CIRCUIT_FORGE_JUCE}/modules")
set(_kit "${CIRCUIT_FORGE_ROOT}/modules/wclap_juce")

# Some JUCE versions split a module into numbered files next to its main one
file(GLOB _split "${_juce}/juce_gui_basics/juce_gui_basics_*.cpp")

add_library(circuit_forge_juce STATIC ${_split}
    "${_kit}/juce_core_wclap.cpp"
    "${_juce}/juce_core/juce_core_CompilationTime.cpp"
    "${_kit}/juce_events_wclap.cpp"
    "${_juce}/juce_data_structures/juce_data_structures.cpp"
    "${_kit}/juce_graphics_wclap.cpp"
    "${_juce}/juce_graphics/juce_graphics_Harfbuzz.cpp"
    "${_juce}/juce_graphics/juce_graphics_Sheenbidi.c"
    "${_kit}/juce_gui_basics_wclap.cpp"
    "${_juce}/juce_gui_extra/juce_gui_extra.cpp"
    "${_juce}/juce_audio_basics/juce_audio_basics.cpp"
    "${_juce}/juce_audio_formats/juce_audio_formats.cpp"
    "${_juce}/juce_audio_processors_headless/juce_audio_processors_headless.cpp"
    "${_juce}/juce_audio_processors/juce_audio_processors.cpp"
    "${_juce}/juce_dsp/juce_dsp.cpp"
    "${_kit}/juce_audio_utils_keyboard_wclap.cpp")
target_include_directories(circuit_forge_juce PUBLIC "${_juce}" "${CIRCUIT_FORGE_ROOT}/modules" "${CIRCUIT_FORGE_CLAP}")

set(_modules core events data_structures graphics gui_basics gui_extra audio_basics audio_devices audio_formats
    audio_processors audio_processors_headless audio_utils dsp)
list(TRANSFORM _modules REPLACE "(.+)" "JUCE_MODULE_AVAILABLE_juce_\\1=1")
set(_formats VST VST3 AU AUv3 AAX Standalone Unity LV2)
list(TRANSFORM _formats REPLACE "(.+)" "JucePlugin_Build_\\1=0")
set(_hosts VST VST3 AU LADSPA LV2 ARA)
list(TRANSFORM _hosts REPLACE "(.+)" "JUCE_PLUGINHOST_\\1=0")
target_compile_definitions(circuit_forge_juce PUBLIC ${_modules} ${_formats} ${_hosts} ${CIRCUIT_FORGE_JUCE_DEFINITIONS}
    JUCE_GLOBAL_MODULE_SETTINGS_INCLUDED=1 JUCE_STANDALONE_APPLICATION=0 JUCE_USE_CURL=0 JUCE_WEB_BROWSER=0
    JUCE_USE_FREETYPE=0 JUCE_USE_FONTCONFIG=0 JUCE_USE_OGGVORBIS=0 JUCE_MODAL_LOOPS_PERMITTED=0 JUCE_ASIO=0
    $<$<CONFIG:Release>:NDEBUG=1>)
target_compile_options(circuit_forge_juce PUBLIC ${CIRCUIT_FORGE_COMPILE_OPTIONS} PRIVATE -w)

# circuit_forge_opengl(<target>): juce_opengl on WebGL 2, for an editor that uses an OpenGLContext. <target> is what the
# editor's sources belong to; the executable that links it gets the link options.
function(circuit_forge_opengl target)
    add_library(circuit_forge_juce_opengl STATIC "${CIRCUIT_FORGE_ROOT}/modules/wclap_juce/juce_opengl_wclap.cpp")
    target_include_directories(circuit_forge_juce_opengl BEFORE PUBLIC "${CIRCUIT_FORGE_ROOT}/modules/wclap_juce/opengl")
    target_compile_definitions(circuit_forge_juce_opengl PUBLIC JUCE_MODULE_AVAILABLE_juce_opengl=1)
    target_compile_options(circuit_forge_juce_opengl PRIVATE -w)
    target_link_libraries(circuit_forge_juce_opengl PUBLIC circuit_forge_juce)
    target_link_options(circuit_forge_juce_opengl INTERFACE -sMIN_WEBGL_VERSION=2 -sMAX_WEBGL_VERSION=2)
    target_link_libraries(${target} PUBLIC circuit_forge_juce_opengl)
endfunction()
