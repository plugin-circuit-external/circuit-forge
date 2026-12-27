# iPlug2 plugins for WebAssembly, see docs/iplug2.md. Set CIRCUIT_FORGE_IPLUG to the plugin's own iPlug2 checkout (its version
# is part of the plugin) before including this file.
#
#   circuit_forge_iplug_module(<target> BUNDLE <dir> INFO <folder of config.h>)
#       <target> holds the plugin's sources. Adds iPlug2 without IGraphics and the CLAP wrapper.
#   circuit_forge_iplug_editor(<target> BUNDLE <dir> INFO <folder of config.h> [PAGE <index.html>] [RESOURCES <file>...])
#       <target> holds the same sources. Adds iPlug2 with IGraphics (NanoVG on WebGL), the page and its script.
#       RESOURCES are found by their names, without folders: LoadFont(), LoadSVG(), LoadBitmap() (also @2x, @3x), OpenURL() of a text

include("${CMAKE_CURRENT_LIST_DIR}/circuit-forge.cmake")

set(_wclap_iplug "${CIRCUIT_FORGE_ROOT}/modules/wclap_iplug")

function(_circuit_forge_iplug_common target info)
    set(iplug "${CIRCUIT_FORGE_IPLUG}")
    target_sources(${target} PRIVATE "${iplug}/IPlug/IPlugAPIBase.cpp" "${iplug}/IPlug/IPlugParameter.cpp"
        "${iplug}/IPlug/IPlugPluginBase.cpp" "${iplug}/IPlug/IPlugProcessor.cpp")
    # The kit's folder first: its IPlug_include_in_plug_hdr.h, IPlug_include_in_plug_src.h and IGraphicsWeb.h replace iPlug2's
    target_include_directories(${target} BEFORE PRIVATE "${_wclap_iplug}")
    target_include_directories(${target} PRIVATE "${info}" "${iplug}/IPlug" "${iplug}/IPlug/Extras" "${iplug}/WDL" "${CIRCUIT_FORGE_CLAP}")
    # EMSCRIPTEN: iPlug2's name for the web, also in the module
    target_compile_definitions(${target} PRIVATE EMSCRIPTEN WCLAP_IPLUG WDL_NO_DEFINE_MINMAX $<$<CONFIG:Release>:NDEBUG>)
    target_compile_options(${target} PRIVATE "-ffile-prefix-map=${iplug}=iPlug2" -Wno-multichar
        "SHELL:-include stdlib.h -include string.h") # WDL gets them by luck elsewhere
endfunction()

function(circuit_forge_iplug_module target)
    cmake_parse_arguments(ARG "" "BUNDLE;INFO" "" ${ARGN})
    target_sources(${target} PRIVATE "${_wclap_iplug}/plugin.cpp")
    _circuit_forge_iplug_common(${target} "${ARG_INFO}")
    target_include_directories(${target} PRIVATE "${_wclap_iplug}/module") # emscripten/html5.h for IPlugTimer.h
    target_compile_definitions(${target} PRIVATE NO_IGRAPHICS IPLUG_DSP=1)
    circuit_forge_memfs(${target})
    circuit_forge_module(${target} BUNDLE "${ARG_BUNDLE}")
endfunction()

function(circuit_forge_iplug_editor target)
    cmake_parse_arguments(ARG "" "BUNDLE;INFO;PAGE" "RESOURCES" ${ARGN})
    if(NOT ARG_PAGE)
        set(ARG_PAGE "${_wclap_iplug}/page/index.html")
    endif()
    set(iplug "${CIRCUIT_FORGE_IPLUG}")
    file(GLOB controls "${iplug}/IGraphics/Controls/*.cpp")
    target_sources(${target} PRIVATE "${_wclap_iplug}/editor.cpp" "${_wclap_iplug}/IGraphicsWeb.cpp" ${controls}
        "${iplug}/IPlug/IPlugTimer.cpp" "${iplug}/IGraphics/IGraphics.cpp" "${iplug}/IGraphics/IControl.cpp"
        "${iplug}/IGraphics/IGraphicsEditorDelegate.cpp")
    _circuit_forge_iplug_common(${target} "${ARG_INFO}")
    set(deps "${iplug}/Dependencies/IGraphics")
    target_include_directories(${target} PRIVATE "${iplug}/IGraphics" "${iplug}/IGraphics/Controls" "${iplug}/IGraphics/Drawing"
        "${iplug}/IGraphics/Platforms" "${iplug}/IGraphics/Extras" "${deps}/NanoVG/src" "${deps}/NanoSVG/src" "${deps}/STB" "${deps}/yoga" "${deps}/yoga/yoga")
    target_compile_definitions(${target} PRIVATE IPLUG_EDITOR=1 IGRAPHICS_NANOVG IGRAPHICS_GLES2)
    target_compile_options(${target} PRIVATE ${CIRCUIT_FORGE_COMPILE_OPTIONS})
    target_link_options(${target} PRIVATE ${CIRCUIT_FORGE_COMPILE_OPTIONS}
        -sMODULARIZE=1 -sEXPORT_NAME=createWebclapUI -sENVIRONMENT=web -sEXPORT_EXCEPTION_HANDLING_HELPERS=1
        -sALLOW_MEMORY_GROWTH=1 -sINITIAL_MEMORY=64MB -sSTACK_SIZE=2MB -sFILESYSTEM=1
        -sEXPORTED_FUNCTIONS=_malloc,_free -sEXPORTED_RUNTIME_METHODS=HEAPU8,UTF8ToString,FS
        -sINCOMING_MODULE_JS_API=canvas,print,printErr,locateFile -lGL)
    foreach(file IN LISTS ARG_RESOURCES)
        get_filename_component(name "${file}" NAME)
        string(REPLACE "@" "@@" source "${file}") # emcc splits at a single one
        string(REPLACE "@" "@@" name "${name}")
        target_link_options(${target} PRIVATE "SHELL:--embed-file \"${source}@/resources/${name}\"")
        set_property(TARGET ${target} APPEND PROPERTY LINK_DEPENDS "${file}")
    endforeach()
    set_target_properties(${target} PROPERTIES OUTPUT_NAME ui SUFFIX ".js" RUNTIME_OUTPUT_DIRECTORY "${ARG_BUNDLE}/ui")
    add_custom_command(TARGET ${target} POST_BUILD COMMAND ${CMAKE_COMMAND} -E copy_if_different
        "${_wclap_iplug}/page/webclap-iplug.js" "${ARG_PAGE}" "${ARG_BUNDLE}/ui" VERBATIM)
endfunction()
