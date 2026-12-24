# DPF plugins (DISTRHO Plugin Framework) for WebAssembly. Set CIRCUIT_FORGE_DPF to the plugin's own DPF checkout (its
# version is part of the plugin) before including this file. Needs dgl/src/pugl-upstream (a submodule of DPF).
#
#   circuit_forge_dpf_module(<target> BUNDLE <dir> INFO <folder of DistrhoPluginInfo.h>)
#       <target> holds the plugin's DSP sources. Adds the CLAP wrapper (modules/wclap_dpf/plugin.cpp).
#   circuit_forge_dpf_editor(<target> BUNDLE <dir> INFO <folder> PAGE <index.html> [UI gles2|gles3])
#       <target> holds the plugin's UI sources. Adds DGL, the UI wrapper (editor.cpp) and the page's script.
#
# DISTRHO_PLUGIN_WANT_DIRECT_ACCESS has to be 0 in DistrhoPluginInfo.h; WCLAP_DPF_VERSION and WCLAP_DPF_DESCRIPTION go
# into the CLAP descriptor.

include("${CMAKE_CURRENT_LIST_DIR}/circuit-forge.cmake")

set(_wclap_dpf "${CIRCUIT_FORGE_ROOT}/modules/wclap_dpf")

function(_circuit_forge_dpf_common target info)
    target_include_directories(${target} PRIVATE "${info}" "${_wclap_dpf}" "${CIRCUIT_FORGE_DPF}/distrho"
        "${CIRCUIT_FORGE_CLAP}")
    # Last: on file systems that ignore case, its Color.hpp and Window.hpp would hide a plugin's own color.hpp
    target_compile_options(${target} PRIVATE "SHELL:-idirafter \"${CIRCUIT_FORGE_DPF}/dgl\"")
    target_compile_definitions(${target} PRIVATE DISTRHO_PLUGIN_TARGET_CLAP $<$<CONFIG:Release>:NDEBUG>)
endfunction()

function(circuit_forge_dpf_module target)
    cmake_parse_arguments(ARG "" "BUNDLE;INFO" "" ${ARGN})
    target_sources(${target} PRIVATE "${_wclap_dpf}/plugin.cpp")
    _circuit_forge_dpf_common(${target} "${ARG_INFO}")
    circuit_forge_module(${target} BUNDLE "${ARG_BUNDLE}")
endfunction()

function(circuit_forge_dpf_editor target)
    cmake_parse_arguments(ARG "" "BUNDLE;INFO;PAGE;UI" "" ${ARGN})
    if(NOT ARG_UI)
        set(ARG_UI gles2)
    endif()
    string(TOUPPER "${ARG_UI}" gles)
    set(src "${CIRCUIT_FORGE_DPF}/dgl/src")
    target_sources(${target} PRIVATE "${_wclap_dpf}/editor.cpp"
        "${src}/Application.cpp" "${src}/ApplicationPrivateData.cpp" "${src}/Color.cpp" "${src}/EventHandlers.cpp"
        "${src}/Geometry.cpp" "${src}/ImageBase.cpp" "${src}/ImageBaseWidgets.cpp" "${src}/Layout.cpp"
        "${src}/Resources.cpp" "${src}/SubWidget.cpp" "${src}/SubWidgetPrivateData.cpp" "${src}/TopLevelWidget.cpp"
        "${src}/TopLevelWidgetPrivateData.cpp" "${src}/Widget.cpp" "${src}/WidgetPrivateData.cpp" "${src}/Window.cpp"
        "${src}/WindowPrivateData.cpp" "${src}/OpenGL.cpp" "${src}/OpenGL3.cpp" "${src}/NanoVG.cpp" "${src}/pugl.cpp")
    _circuit_forge_dpf_common(${target} "${ARG_INFO}")
    target_include_directories(${target} PRIVATE "${src}/pugl-upstream/include")
    target_compile_definitions(${target} PRIVATE DGL_OPENGL DGL_USE_OPENGL3 DGL_USE_GLES DGL_USE_${gles} HAVE_DGL HAVE_OPENGL)
    target_compile_options(${target} PRIVATE ${CIRCUIT_FORGE_COMPILE_OPTIONS})
    target_link_options(${target} PRIVATE ${CIRCUIT_FORGE_COMPILE_OPTIONS}
        -sMODULARIZE=1 -sEXPORT_NAME=createWebclapUI -sENVIRONMENT=web -sEXPORT_EXCEPTION_HANDLING_HELPERS=1
        -sALLOW_MEMORY_GROWTH=1 -sINITIAL_MEMORY=64MB -sSTACK_SIZE=2MB -sFILESYSTEM=1
        -sEXPORTED_FUNCTIONS=_malloc,_free -sEXPORTED_RUNTIME_METHODS=HEAPU8,UTF8ToString,FS
        -sINCOMING_MODULE_JS_API=canvas,print,printErr,locateFile,preRun -lEGL -lGL)
    if(ARG_UI STREQUAL "gles3")
        target_link_options(${target} PRIVATE -sMAX_WEBGL_VERSION=2 -sFULL_ES3=1)
    endif()
    set_target_properties(${target} PROPERTIES OUTPUT_NAME ui SUFFIX ".js" RUNTIME_OUTPUT_DIRECTORY "${ARG_BUNDLE}/ui")
    add_custom_command(TARGET ${target} POST_BUILD COMMAND ${CMAKE_COMMAND} -E copy_if_different
        "${_wclap_dpf}/page/webclap-dpf.js" "${ARG_PAGE}" "${ARG_BUNDLE}/ui" VERBATIM)
endfunction()
