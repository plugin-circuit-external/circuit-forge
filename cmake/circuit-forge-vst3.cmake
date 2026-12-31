# Plugins made with Steinberg's SDK and VSTGUI for WebAssembly, see docs/vst3.md. The SDK is the kit's own (scripts/fetch-vst3.sh),
# whatever version the plugin names: from 3.8.0 on it is under the MIT licence.
#
#   circuit_forge_vst3_module(<target> BUNDLE <dir> ID <CLAP id> SIZE <width> <height> [DESCRIPTION <text>] [FEATURES <feature>...]
#           [NO_EDITOR <class name>...])
#       <target> holds the plugin's sources, also its factory. SIZE is the editor's, until it opens. FEATURES are added to those
#       that follow from the plugin's own categories. NO_EDITOR are the effects of the factory whose createView() gives none: they
#       get the kit's own page. A plugin without any editor names all of its effects and leaves circuit_forge_vst3_editor() out.
#   circuit_forge_vst3_editor(<target> BUNDLE <dir> [PAGE <index.html>] [RESOURCES <file>...])
#       <target> holds the same sources: the page runs the plugin's controller. RESOURCES are found by their names: the .uidesc
#       files, pictures and fonts of the original's smtg_target_add_plugin_resources().

include("${CMAKE_CURRENT_LIST_DIR}/circuit-forge.cmake")

set(CIRCUIT_FORGE_VST3 "${CIRCUIT_FORGE_ROOT}/.vst3sdk" CACHE PATH "The patched SDK of scripts/fetch-vst3.sh")
set(_wclap_vst3 "${CIRCUIT_FORGE_ROOT}/modules/wclap_vst3")

function(_circuit_forge_vst3_common target)
    set(sdk "${CIRCUIT_FORGE_VST3}")
    if(NOT TARGET circuit_forge_vst3)
        file(GLOB sources "${sdk}/base/source/*.cpp" "${sdk}/base/thread/source/*.cpp" "${sdk}/pluginterfaces/base/*.cpp"
            "${sdk}/public.sdk/source/vst/*.cpp")
        list(FILTER sources EXCLUDE REGEX "/(fdynlib|vstgui_linux_runloop_support|vstgui_win32_bundle_support|vstsinglecomponenteffect|vsteditcontroller)\\.cpp$")
        list(APPEND sources "${sdk}/public.sdk/source/common/commoniids.cpp" "${sdk}/public.sdk/source/common/commonstringconvert.cpp"
            "${sdk}/public.sdk/source/common/memorystream.cpp" "${sdk}/public.sdk/source/common/pluginview.cpp"
            "${sdk}/public.sdk/source/common/threadchecker_linux.cpp" "${sdk}/public.sdk/source/common/readfile.cpp"
            "${sdk}/public.sdk/source/main/linuxmain.cpp" "${sdk}/public.sdk/source/main/moduleinit.cpp"
            "${sdk}/public.sdk/source/main/pluginfactory.cpp" "${sdk}/public.sdk/source/vst/utility/stringconvert.cpp"
            "${sdk}/public.sdk/source/vst/utility/mpeprocessor.cpp" "${sdk}/public.sdk/source/vst/utility/dataexchange.cpp"
            "${sdk}/public.sdk/source/vst/utility/systemtime.cpp" "${sdk}/public.sdk/source/vst/utility/vst2persistence.cpp"
            "${sdk}/vstgui4/vstgui/vstgui.cpp" "${sdk}/vstgui4/vstgui/vstgui_uidescription.cpp" "${sdk}/vstgui4/vstgui/plugin-bindings/vst3editor.cpp"
            "${sdk}/vstgui4/vstgui/plugin-bindings/vst3groupcontroller.cpp" "${sdk}/vstgui4/vstgui/plugin-bindings/vst3padcontroller.cpp")
        # A library of objects: their static objects register themselves, a linker would leave them out of an archive
        add_library(circuit_forge_vst3 OBJECT ${sources})
        target_include_directories(circuit_forge_vst3 PUBLIC "${sdk}" "${sdk}/vstgui4" "${_wclap_vst3}")
        # VSTGUI_LIVE_EDITING, the editor for editors, stays off
        target_compile_definitions(circuit_forge_vst3 PUBLIC $<IF:$<CONFIG:Debug>,DEVELOPMENT=1,RELEASE=1> $<$<NOT:$<CONFIG:Debug>>:NDEBUG> SMTG_MODULE_IS_BUNDLE=0 VSTGUI_OPENGL_SUPPORT=0)
        target_compile_features(circuit_forge_vst3 PUBLIC cxx_std_17)
        set_source_files_properties("${sdk}/public.sdk/source/common/threadchecker_linux.cpp" PROPERTIES COMPILE_OPTIONS "-include;exception")
        if(NOT EMSCRIPTEN)
            target_compile_definitions(circuit_forge_vst3 PRIVATE _WASI_EMULATED_SIGNAL CLOCK_BOOTTIME=CLOCK_MONOTONIC)
            target_link_libraries(circuit_forge_vst3 INTERFACE wasi-emulated-signal)
        endif()
        target_compile_options(circuit_forge_vst3 PUBLIC "-ffile-prefix-map=${sdk}=plugin-sdk" -Wno-multichar -Wno-pragma-pack PRIVATE ${CIRCUIT_FORGE_COMPILE_OPTIONS} -w)
        # This one is an archive: a plugin with vstsinglecomponenteffect.cpp among its sources brings the same symbols
        add_library(circuit_forge_vst3_controller STATIC "${sdk}/public.sdk/source/vst/vsteditcontroller.cpp")
        target_link_libraries(circuit_forge_vst3_controller PUBLIC circuit_forge_vst3)
        target_compile_options(circuit_forge_vst3_controller PRIVATE ${CIRCUIT_FORGE_COMPILE_OPTIONS} -w)
    endif()
    target_link_libraries(${target} PRIVATE circuit_forge_vst3 circuit_forge_vst3_controller)
    # What the SDK's own smtg_target_configure_version_file() writes from the version in project()
    foreach(part MAJOR MINOR PATCH TWEAK)
        set(${part} "${PROJECT_VERSION_${part}}")
        if("${${part}}" STREQUAL "")
            set(${part} 0)
        endif()
    endforeach()
    file(CONFIGURE OUTPUT "${CMAKE_CURRENT_BINARY_DIR}/vst3/projectversion.h" @ONLY CONTENT [[#pragma once
#define MAJOR_VERSION_STR "@MAJOR@"
#define MAJOR_VERSION_INT @MAJOR@
#define SUB_VERSION_STR "@MINOR@"
#define SUB_VERSION_INT @MINOR@
#define RELEASE_NUMBER_STR "@PATCH@"
#define RELEASE_NUMBER_INT @PATCH@
#define BUILD_NUMBER_STR "@TWEAK@"
#define BUILD_NUMBER_INT @TWEAK@
#define FULL_VERSION_STR "@MAJOR@.@MINOR@.@PATCH@.@TWEAK@"
#define VERSION_STR "@MAJOR@.@MINOR@.@PATCH@"
]])
    target_include_directories(${target} PRIVATE "${CMAKE_CURRENT_BINARY_DIR}/vst3")
endfunction()

function(circuit_forge_vst3_module target)
    cmake_parse_arguments(ARG "" "BUNDLE;ID;DESCRIPTION" "SIZE;FEATURES;NO_EDITOR" ${ARGN})
    if(NOT ARG_ID OR NOT ARG_SIZE)
        message(FATAL_ERROR "circuit_forge_vst3_module needs ID and SIZE")
    endif()
    list(TRANSFORM ARG_NO_EDITOR REPLACE "(.+)" "\"\\1\"," OUTPUT_VARIABLE noEditor)
    list(JOIN noEditor " " noEditor)
    _circuit_forge_vst3_common(${target})
    target_sources(${target} PRIVATE "${_wclap_vst3}/plugin.cpp" "${_wclap_vst3}/vstgui_none.cpp")
    list(GET ARG_SIZE 0 width)
    list(GET ARG_SIZE 1 height)
    list(JOIN ARG_FEATURES "," features)
    set_property(SOURCE "${_wclap_vst3}/plugin.cpp" APPEND PROPERTY COMPILE_DEFINITIONS WCLAP_VST3_ID="${ARG_ID}" WCLAP_VST3_DESCRIPTION="${ARG_DESCRIPTION}"
        WCLAP_VST3_FEATURES="${features}" WCLAP_VST3_WIDTH=${width} WCLAP_VST3_HEIGHT=${height}
        "WCLAP_VST3_NO_EDITOR=${noEditor}")
    target_include_directories(${target} PRIVATE "${CIRCUIT_FORGE_CLAP}")
    circuit_forge_module(${target} BUNDLE "${ARG_BUNDLE}")
    if(ARG_NO_EDITOR)
        circuit_forge_page(${target} BUNDLE "${ARG_BUNDLE}" NAME no-editor.html)
    endif()
endfunction()

function(circuit_forge_vst3_editor target)
    cmake_parse_arguments(ARG "" "BUNDLE;PAGE" "RESOURCES" ${ARGN})
    if(NOT ARG_PAGE)
        set(ARG_PAGE "${_wclap_vst3}/page/index.html")
    endif()
    _circuit_forge_vst3_common(${target})
    target_sources(${target} PRIVATE "${_wclap_vst3}/editor.cpp" "${_wclap_vst3}/vstgui_web.cpp")
    target_compile_options(${target} PRIVATE ${CIRCUIT_FORGE_COMPILE_OPTIONS})
    target_link_options(${target} PRIVATE ${CIRCUIT_FORGE_COMPILE_OPTIONS}
        -sMODULARIZE=1 -sEXPORT_NAME=createWebclapUI -sENVIRONMENT=web
        -sALLOW_MEMORY_GROWTH=1 -sINITIAL_MEMORY=32MB -sSTACK_SIZE=2MB -sFILESYSTEM=1
        -sEXPORTED_FUNCTIONS=_malloc,_free -sEXPORTED_RUNTIME_METHODS=HEAPU8,UTF8ToString,FS,getExceptionMessage
        -sINCOMING_MODULE_JS_API=canvas,print,printErr,locateFile)
    foreach(file IN LISTS ARG_RESOURCES)
        get_filename_component(name "${file}" NAME)
        string(REPLACE "@" "@@" source "${file}") # emcc splits at a single one
        string(REPLACE "@" "@@" name "${name}")
        target_link_options(${target} PRIVATE "SHELL:--embed-file \"${source}@/resources/${name}\"")
        set_property(TARGET ${target} APPEND PROPERTY LINK_DEPENDS "${file}")
    endforeach()
    set_target_properties(${target} PROPERTIES OUTPUT_NAME ui SUFFIX ".js" RUNTIME_OUTPUT_DIRECTORY "${ARG_BUNDLE}/ui")
    add_custom_command(TARGET ${target} POST_BUILD COMMAND ${CMAKE_COMMAND} -E copy_if_different
        "${_wclap_vst3}/page/webclap-vst3.js" "${ARG_PAGE}" "${ARG_BUNDLE}/ui" VERBATIM)
endfunction()
