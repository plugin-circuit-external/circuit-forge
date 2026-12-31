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

# circuit_forge_page(<target> BUNDLE <dir> [NAME <file>]): the kit's own interface for a plugin that has none, as <dir>/ui
# (docs/page.md). For the module's target. The plugin's clap_entry gets another name, page.cpp puts its layer around it. With NAME
# the page isn't index.html: for bundles in which other plugins have their own editor, these keep it.
function(circuit_forge_page target)
    cmake_parse_arguments(ARG "" "BUNDLE;NAME" "" ${ARGN})
    if(ARG_NAME)
        target_compile_definitions(${target} PRIVATE CIRCUIT_FORGE_PAGE_FOR_SOME=1)
    else()
        set(ARG_NAME index.html)
    endif()
    set(dir "${CIRCUIT_FORGE_ROOT}/modules/wclap_page")
    set(files "${dir}/font/barlow-semi-condensed-latin-500-normal.woff2"
        "${dir}/font/barlow-semi-condensed-latin-600-normal.woff2")
    target_sources(${target} PRIVATE "${dir}/page.cpp")
    target_include_directories(${target} PRIVATE "${CIRCUIT_FORGE_CLAP}")
    target_compile_definitions(${target} PRIVATE clap_entry=circuit_forge_wrapped_entry CIRCUIT_FORGE_PAGE="/ui/${ARG_NAME}")
    set_property(TARGET ${target} APPEND PROPERTY LINK_DEPENDS ${files} "${dir}/index.html")
    add_custom_command(TARGET ${target} POST_BUILD
        COMMAND ${CMAKE_COMMAND} -E make_directory "${ARG_BUNDLE}/ui"
        COMMAND ${CMAKE_COMMAND} -E copy_if_different ${files} "${ARG_BUNDLE}/ui"
        COMMAND ${CMAKE_COMMAND} -E copy_if_different "${dir}/index.html" "${ARG_BUNDLE}/ui/${ARG_NAME}" VERBATIM)
endfunction()

# circuit_forge_binary_data(<out var> <namespace> <file>...): JUCE-style BinaryData without juceaide
function(circuit_forge_binary_data out namespace)
    set(dir "${CMAKE_CURRENT_BINARY_DIR}/generated")
    string(REPLACE ";" "\n" list "${ARGN}") # in a file: thousands of names are too long for a command
    file(GENERATE OUTPUT "${dir}/${namespace}.txt" CONTENT "${list}\n")
    add_custom_command(OUTPUT "${dir}/${namespace}.h" "${dir}/${namespace}.cpp"
        COMMAND python3 "${CIRCUIT_FORGE_ROOT}/scripts/binary_data.py" "${dir}" ${namespace} "@${dir}/${namespace}.txt"
        DEPENDS ${ARGN} "${dir}/${namespace}.txt" "${CIRCUIT_FORGE_ROOT}/scripts/binary_data.py" VERBATIM)
    set(${out} "${dir}/${namespace}.cpp" "${dir}/${namespace}.h" PARENT_SCOPE)
endfunction()

# circuit_forge_memfs(<target> [ROOT <path in the module> BASE <folder> FILES <file>...]): a file system in memory for a
# module (modules/wclap_core/memfs.h). FILES go into the module and appear at ROOT, with their paths relative to BASE.
# Call it again for files of another folder. Files are read through their paths, nothing copies them.
function(circuit_forge_memfs target)
    cmake_parse_arguments(ARG "" "ROOT;BASE" "FILES" ${ARGN})
    get_target_property(done ${target} CIRCUIT_FORGE_MEMFS)
    if(NOT done)
        set(done 1)
        target_sources(${target} PRIVATE "${CIRCUIT_FORGE_ROOT}/modules/wclap_core/memfs.cpp")
        target_include_directories(${target} PRIVATE "${CIRCUIT_FORGE_ROOT}/modules/wclap_core")
        foreach(call fd_prestat_get fd_prestat_dir_name fd_fdstat_get fd_fdstat_set_flags fd_filestat_get
                fd_filestat_set_size fd_filestat_set_times fd_sync fd_datasync fd_close fd_seek fd_tell fd_read fd_pread
                fd_write fd_pwrite fd_readdir path_open path_filestat_get path_filestat_set_times path_create_directory
                path_remove_directory path_unlink_file path_rename path_readlink path_symlink path_link)
            target_link_options(${target} PRIVATE -Wl,--wrap=__wasi_${call})
        endforeach()
    endif()
    if(ARG_FILES)
        math(EXPR done "${done} + 1")
        set(source "${CMAKE_CURRENT_BINARY_DIR}/generated/${target}-memfs-${done}.s")
        string(REPLACE ";" "\n" list "${ARG_FILES}")
        file(GENERATE OUTPUT "${source}.txt" CONTENT "${list}\n")
        add_custom_command(OUTPUT "${source}" "${source}.cpp"
            COMMAND python3 "${CIRCUIT_FORGE_ROOT}/scripts/embed_files.py" "${source}" "${ARG_ROOT}" "${ARG_BASE}" "${source}.txt"
            DEPENDS ${ARG_FILES} "${source}.txt" "${CIRCUIT_FORGE_ROOT}/scripts/embed_files.py" VERBATIM)
        set_source_files_properties("${source}" PROPERTIES LANGUAGE ASM)
        target_sources(${target} PRIVATE "${source}" "${source}.cpp")
    endif()
    set_target_properties(${target} PROPERTIES CIRCUIT_FORGE_MEMFS ${done})
endfunction()
