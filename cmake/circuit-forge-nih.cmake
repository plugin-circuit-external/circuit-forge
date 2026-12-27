# NIH-plug plugins (Rust) with a VIZIA or egui editor for WebAssembly, see docs/nih-plug.md. The port has wclap/Cargo.toml with one
# static library for both halves.
#
#   circuit_forge_nih_module(<target> BUNDLE <dir> LIBRARY <name> PLUGIN <crate folder> [FRAMEWORK <folder with nih_plug>]
#                            [FEATURES <name>...])
#   circuit_forge_nih_editor(<target> BUNDLE <dir> LIBRARY <name> PLUGIN <crate folder> [FRAMEWORK <folder with nih_plug>]
#                            [FEATURES <name>...] [PAGE <index.html>])
#   A Rust plugin with a CLAP of its own: circuit-forge-rust.cmake.
#
#       LIBRARY is the name in wclap/Cargo.toml, FEATURES are some of its own: the halves can have different ones. <target> can hold more C++ sources, but needs none. Without FRAMEWORK NIH-plug comes
#       from the git revision in the original's Cargo.lock.
#
# The Rust toolchain comes from scripts/fetch-rust.sh. CIRCUIT_FORGE_RUST (environment) is its folder.

include("${CMAKE_CURRENT_LIST_DIR}/circuit-forge.cmake")

set(_wclap_nih "${CIRCUIT_FORGE_ROOT}/modules/wclap_nih")

if(DEFINED ENV{CIRCUIT_FORGE_RUST})
    set(CIRCUIT_FORGE_RUST "$ENV{CIRCUIT_FORGE_RUST}")
else()
    set(CIRCUIT_FORGE_RUST "${CIRCUIT_FORGE_ROOT}/.rust")
endif()

function(_circuit_forge_nih_library target library plugin framework features)
    file(STRINGS "${CIRCUIT_FORGE_ROOT}/scripts/fetch-rust.sh" version REGEX "^version=")
    string(REPLACE "version=" "" version "${version}")
    file(GLOB toolchain "${CIRCUIT_FORGE_RUST}/rustup/toolchains/${version}-*")
    if(NOT toolchain)
        message(FATAL_ERROR "No Rust ${version} in ${CIRCUIT_FORGE_RUST}: run scripts/fetch-rust.sh")
    endif()

    list(JOIN features "," features)
    set(rust "${CMAKE_BINARY_DIR}/rust")
    set(cargo ${CMAKE_COMMAND} -E env --unset=RUSTFLAGS --unset=RUSTC_WRAPPER --unset=RUSTUP_TOOLCHAIN
        "RUSTUP_HOME=${CIRCUIT_FORGE_RUST}/rustup" "CARGO_HOME=${CIRCUIT_FORGE_RUST}/cargo" "RUSTC=${toolchain}/bin/rustc")
    execute_process(COMMAND ${cargo} python3 "${CIRCUIT_FORGE_ROOT}/scripts/nih_crates.py"
        "${CIRCUIT_FORGE_PORT}" "${plugin}" "${framework}" "${toolchain}/bin/cargo" "${rust}" COMMAND_ERROR_IS_FATAL ANY)
    file(GLOB_RECURSE inputs CONFIGURE_DEPENDS "${CIRCUIT_FORGE_ROOT}/patches/rust/*.patch" "${_wclap_nih}/rust/*.rs" "${_wclap_nih}/rust/*.toml")
    set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS ${inputs}
        "${CMAKE_SOURCE_DIR}/Cargo.toml" "${CIRCUIT_FORGE_PORT}/Cargo.lock" "${CIRCUIT_FORGE_ROOT}/scripts/nih_crates.py")

    # For scripts/rust_metadata.py
    if(EMSCRIPTEN)
        set(triple wasm32-unknown-emscripten)
    else()
        set(triple wasm32-wasip1-threads)
    endif()
    string(REPLACE ";" "\", \"" words "${cargo};${toolchain}/bin/cargo")
    file(WRITE "${rust}/cargo.json" "{\"cargo\": [\"${words}\"], \"target\": \"${triple}\", \"features\": \"${features}\", \"toolchain\": \"${toolchain}\"}\n")

    # No path of this machine may get into the bundle. The last one that fits counts
    set(flags -Ctarget-feature=+simd128
        "--remap-path-prefix=${CIRCUIT_FORGE_PORT}=." "--remap-path-prefix=${rust}=rust"
        "--remap-path-prefix=${CIRCUIT_FORGE_RUST}/cargo=cargo" "--remap-path-prefix=${toolchain}=toolchain")
    string(ASCII 31 separator)
    list(JOIN flags "${separator}" flags)

    set(archive "${rust}/target/${triple}/release/lib${library}.a")
    # Cargo knows best what has changed
    add_custom_target(${target}_rust
        COMMAND ${cargo} "CARGO_ENCODED_RUSTFLAGS=${flags}"
            "${toolchain}/bin/cargo" build --release --locked --lib --target ${triple}
            --features "${features}" --manifest-path "${rust}/port/Cargo.toml" --target-dir "${rust}/target"
        BYPRODUCTS "${archive}" USES_TERMINAL VERBATIM)
    add_dependencies(${target} ${target}_rust)
    target_link_libraries(${target} PRIVATE "${archive}")
    target_include_directories(${target} PRIVATE "${CIRCUIT_FORGE_CLAP}")
endfunction()

function(circuit_forge_nih_module target)
    cmake_parse_arguments(ARG "" "BUNDLE;LIBRARY;PLUGIN;FRAMEWORK" "FEATURES" ${ARGN})
    target_sources(${target} PRIVATE "${_wclap_nih}/plugin.cpp")
    _circuit_forge_nih_library(${target} "${ARG_LIBRARY}" "${ARG_PLUGIN}" "${ARG_FRAMEWORK}" "${ARG_FEATURES}")
    circuit_forge_module(${target} BUNDLE "${ARG_BUNDLE}")
endfunction()

function(circuit_forge_nih_editor target)
    cmake_parse_arguments(ARG "" "BUNDLE;LIBRARY;PLUGIN;FRAMEWORK;PAGE" "FEATURES" ${ARGN})
    if(NOT ARG_PAGE)
        set(ARG_PAGE "${_wclap_nih}/page/index.html")
    endif()
    target_sources(${target} PRIVATE "${_wclap_nih}/editor.cpp")
    _circuit_forge_nih_library(${target} "${ARG_LIBRARY}" "${ARG_PLUGIN}" "${ARG_FRAMEWORK}" "${ARG_FEATURES}")
    target_compile_options(${target} PRIVATE ${CIRCUIT_FORGE_COMPILE_OPTIONS})
    target_link_options(${target} PRIVATE ${CIRCUIT_FORGE_COMPILE_OPTIONS}
        -sMODULARIZE=1 -sEXPORT_NAME=createWebclapUI -sENVIRONMENT=web
        -sALLOW_MEMORY_GROWTH=1 -sINITIAL_MEMORY=64MB -sSTACK_SIZE=2MB -sFILESYSTEM=1
        # Rust's library comes with landing pads of the older kind, and a module can't have both
        -sBINARYEN_EXTRA_PASSES=--translate-to-exnref
        -sMIN_WEBGL_VERSION=2 -sMAX_WEBGL_VERSION=2 -sGL_ENABLE_GET_PROC_ADDRESS=1 -lhtml5_webgl.js
        -sEXPORTED_RUNTIME_METHODS=HEAPU8,UTF8ToString,stringToNewUTF8
        -sEXPORTED_FUNCTIONS=_malloc,_free,_baseview_web_frame,_wclap_nih_check_name,_wclap_nih_answer_name,_wclap_nih_picked_file,_baseview_web_resized,_baseview_web_mouse_moved,_baseview_web_mouse_button,_baseview_web_mouse_inside,_baseview_web_wheel,_baseview_web_key,_baseview_web_focus,_vizia_web_paste
        -sINCOMING_MODULE_JS_API=canvas,print,printErr,locateFile,preRun)
    set_target_properties(${target} PROPERTIES OUTPUT_NAME ui SUFFIX ".js" RUNTIME_OUTPUT_DIRECTORY "${ARG_BUNDLE}/ui")
    add_custom_command(TARGET ${target} POST_BUILD COMMAND ${CMAKE_COMMAND} -E copy_if_different
        "${_wclap_nih}/page/webclap-nih.js" "${ARG_PAGE}" "${ARG_BUNDLE}/ui" VERBATIM)
endfunction()
