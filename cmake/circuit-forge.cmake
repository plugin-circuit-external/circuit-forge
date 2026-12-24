# circuit-forge: build a plugin as a WCLAP. A port includes this file and configures twice from one tree:
#
#   -DCMAKE_TOOLCHAIN_FILE=<forge>/cmake/toolchain-threaded.cmake   module.wasm, shared memory + thread-attach shim
#   emcmake cmake                                                   ui.wasm, the editor (ports without one skip it)
#
# The threaded module is the only one we ship. A web page that isn't cross-origin isolated runs it in one audio
# worklet: the host creates the shared memory there and refuses `wasi.thread-spawn` with a negative result (see
# test-host/). toolchain-single.cmake builds a non-shared module, only as a reference to compare against.
#
# scripts/fetch-toolchains.sh downloads the compilers, JUCE and CLAP; scripts/build-port.sh runs both configurations.
#
# CIRCUIT_FORGE_VARIANT is "threaded", "editor" or "single" (the reference).

option(CIRCUIT_FORGE_EXCEPTIONS "C++ exceptions (the original wclap-bridge refuses modules that contain them)" ON)

get_filename_component(CIRCUIT_FORGE_ROOT "${CMAKE_CURRENT_LIST_DIR}/.." ABSOLUTE)
set(CIRCUIT_FORGE_CLAP "${CIRCUIT_FORGE_ROOT}/.toolchains/clap-1.2.10/include" CACHE PATH "CLAP 1.2.10 include directory")

if(EMSCRIPTEN)
    set(CIRCUIT_FORGE_VARIANT editor)
elseif(CMAKE_CXX_COMPILER_TARGET MATCHES "-threads$")
    set(CIRCUIT_FORGE_VARIANT threaded)
elseif(CMAKE_SYSTEM_NAME STREQUAL "WASI")
    set(CIRCUIT_FORGE_VARIANT single)
else()
    message(FATAL_ERROR "circuit-forge builds for WebAssembly only: set a toolchain file or use emcmake")
endif()

# Standard (exnref) exceptions: Wasmtime has no legacy ones. No fused multiply-add: results must not depend on the engine.
# __FILE__ must not carry the builder's folders: the port is the folder above its wclap/.
get_filename_component(CIRCUIT_FORGE_PORT "${CMAKE_SOURCE_DIR}/.." ABSOLUTE)
set(CIRCUIT_FORGE_COMPILE_OPTIONS -msimd128 -ffp-contract=off
    "-ffile-prefix-map=${CIRCUIT_FORGE_PORT}=." "-ffile-prefix-map=${CIRCUIT_FORGE_ROOT}=circuit-forge")
if(EMSCRIPTEN)
    list(APPEND CIRCUIT_FORGE_COMPILE_OPTIONS -fwasm-exceptions -sWASM_LEGACY_EXCEPTIONS=0)
elseif(CIRCUIT_FORGE_EXCEPTIONS)
    list(APPEND CIRCUIT_FORGE_COMPILE_OPTIONS -fwasm-exceptions "SHELL:-mllvm -wasm-use-legacy-eh=false")
    set(CIRCUIT_FORGE_LINK_EXCEPTIONS -fwasm-exceptions -lunwind)
else()
    list(APPEND CIRCUIT_FORGE_COMPILE_OPTIONS "$<$<COMPILE_LANGUAGE:CXX>:-fno-exceptions>")
endif()

# circuit_forge_module(<target> BUNDLE <dir>): links the executable <target> as <dir>/module.wasm
function(circuit_forge_module target)
    cmake_parse_arguments(ARG "" "BUNDLE" "" ${ARGN})
    target_compile_options(${target} PRIVATE ${CIRCUIT_FORGE_COMPILE_OPTIONS})
    target_link_options(${target} PRIVATE
        --no-wasm-opt # clang runs any wasm-opt it finds in PATH: the module must not depend on that
        -mexec-model=reactor ${CIRCUIT_FORGE_LINK_EXCEPTIONS}
        -Wl,--max-memory=2147483648 -Wl,-z,stack-size=1048576 -Wl,--export-table -Wl,--growable-table
        -Wl,--export=clap_entry -Wl,--export=malloc -Wl,--export=free
        "$<$<CONFIG:Release>:-Wl,--strip-debug>")
    target_sources(${target} PRIVATE "${CIRCUIT_FORGE_ROOT}/modules/wclap_core/dl-stub.c")
    if(CIRCUIT_FORGE_VARIANT STREQUAL "threaded")
        target_sources(${target} PRIVATE
            "${CIRCUIT_FORGE_ROOT}/modules/wclap_core/thread-shim.c"
            "${CIRCUIT_FORGE_ROOT}/modules/wclap_core/attach.s")
    endif()
    set_target_properties(${target} PROPERTIES OUTPUT_NAME module SUFFIX ".wasm" RUNTIME_OUTPUT_DIRECTORY "${ARG_BUNDLE}")
endfunction()

# circuit_forge_editor(<target> BUNDLE <dir> PAGE <index.html>): links <target> as <dir>/ui/ui.js + ui.wasm
function(circuit_forge_editor target)
    cmake_parse_arguments(ARG "" "BUNDLE;PAGE" "" ${ARGN})
    target_compile_options(${target} PRIVATE ${CIRCUIT_FORGE_COMPILE_OPTIONS})
    target_link_options(${target} PRIVATE ${CIRCUIT_FORGE_COMPILE_OPTIONS}
        -sMODULARIZE=1 -sEXPORT_NAME=createWebclapUI -sENVIRONMENT=web,worker
        -sALLOW_MEMORY_GROWTH=1 -sINITIAL_MEMORY=128MB -sSTACK_SIZE=2MB -sFILESYSTEM=1
        -sEXPORTED_FUNCTIONS=_malloc,_free
        -sEXPORTED_RUNTIME_METHODS=HEAPU8,HEAP32,UTF8ToString,stringToNewUTF8,FS)
    set_target_properties(${target} PROPERTIES OUTPUT_NAME ui SUFFIX ".js" RUNTIME_OUTPUT_DIRECTORY "${ARG_BUNDLE}/ui")
    add_custom_command(TARGET ${target} POST_BUILD COMMAND ${CMAKE_COMMAND} -E copy_if_different
        "${CIRCUIT_FORGE_ROOT}/modules/wclap_juce/page/webclap-ui.js"
        "${CIRCUIT_FORGE_ROOT}/modules/wclap_juce/page/webclap-ui-worker.js" "${ARG_PAGE}" "${ARG_BUNDLE}/ui" VERBATIM)
endfunction()

# circuit_forge_binary_data(<out var> <namespace> <file>...): JUCE-style BinaryData without juceaide
function(circuit_forge_binary_data out namespace)
    set(dir "${CMAKE_CURRENT_BINARY_DIR}/generated")
    add_custom_command(OUTPUT "${dir}/${namespace}.h" "${dir}/${namespace}.cpp"
        COMMAND python3 "${CIRCUIT_FORGE_ROOT}/scripts/binary_data.py" "${dir}" ${namespace} ${ARGN}
        DEPENDS ${ARGN} "${CIRCUIT_FORGE_ROOT}/scripts/binary_data.py" VERBATIM)
    set(${out} "${dir}/${namespace}.cpp" "${dir}/${namespace}.h" PARENT_SCOPE)
endfunction()
