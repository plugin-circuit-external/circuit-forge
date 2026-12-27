# Rust plugins that bring their own CLAP, such as with clap-sys, for WebAssembly, see docs/rust-clap.md. The port has wclap/Cargo.toml
# with one static library for both halves, which calls wclap_page::export_plugin!().
#
#   circuit_forge_rust_module(<target> BUNDLE <dir> LIBRARY <name> PLUGIN <crate folder> [FEATURES <name>...])
#   circuit_forge_rust_editor(<target> BUNDLE <dir> LIBRARY <name> PLUGIN <crate folder> [FEATURES <name>...]
#                             [PAGE <index.html>])
#
# Arguments and toolchain are those of circuit-forge-nih.cmake, whose wrapper and page they share.

include("${CMAKE_CURRENT_LIST_DIR}/circuit-forge-nih.cmake")

function(circuit_forge_rust_module target)
    target_compile_definitions(${target} PRIVATE WCLAP_RUST=1)
    circuit_forge_nih_module(${target} FRAMEWORK none ${ARGN})
endfunction()

function(circuit_forge_rust_editor target)
    target_compile_definitions(${target} PRIVATE WCLAP_RUST=1)
    circuit_forge_nih_editor(${target} FRAMEWORK none ${ARGN})
endfunction()
