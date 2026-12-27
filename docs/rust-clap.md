# Porting a Rust plugin that brings its own CLAP

Rust plugins without NIH-plug, that implement CLAP themselves, for example with `clap-sys`. The whole plugin runs twice: as the WCLAP's module,
without its editor, and in the page, without audio and with its real editor. Read [PORTING.md](../PORTING.md) first, then
[nih-plug.md](nih-plug.md): toolchain, crates, patches, files, dialogs and most of its limits are the same. This is what differs.

Tried with OctaSine (`clap-sys` and iced 0.8 through iced_baseview and iced_glow), in Chromium, WebKit and Firefox on macOS. A plugin without an
editor, and one with egui or VIZIA but without NIH-plug, are **untested**.

| Part | What it does |
| --- | --- |
| `cmake/circuit-forge-rust.cmake` | `circuit_forge_rust_module()` and `circuit_forge_rust_editor()`: those of NIH-plug, for any CLAP |
| `modules/wclap_nih/rust/wclap_page` | `export_plugin!()`, and what the port's Rust code can use: messages, files, dialogs, downloads. `wclap_nih` has it in it, too |
| `modules/wclap_nih/plugin.cpp`, `editor.cpp` | The same wrapper and page as for NIH-plug, built with `WCLAP_RUST=1` |
| `patches/rust/iced_*.patch` | iced 0.8's window, its OpenGL renderer and its fonts |

## The port's `wclap/`

`CMakeLists.txt`, as OctaSine's:

```cmake
include("${CIRCUIT_FORGE}/cmake/circuit-forge-rust.cmake")
set(RUST LIBRARY my_plugin PLUGIN "${CMAKE_CURRENT_LIST_DIR}/../plugin")
add_executable(my-plugin)
if(EMSCRIPTEN)
    circuit_forge_rust_editor(my-plugin BUNDLE "${BUNDLE}" ${RUST} FEATURES clap gui)
else()
    circuit_forge_rust_module(my-plugin BUNDLE "${BUNDLE}" ${RUST} FEATURES clap)
endif()
```

`FEATURES` are the manifest's own. Give the editor one, if the plugin hasn't, and leave it out of the module: a window can't be built there.

The plugin's `lib.rs` includes the port's code, only for WebAssembly, and leaves out its exported `clap_entry`: the module has one already, and rustc doesn't
export a static from a static library for Emscripten.

```rust
#[cfg(target_family = "wasm")]
#[path = "../../wclap/src/lib.rs"]
mod wclap;
```

```rust
// wclap/src/lib.rs
#[cfg(target_os = "wasi")]
fn page_setup(_plugin: *const std::ffi::c_void) -> wclap_page::module::PageSetup {
    wclap_page::module::PageSetup::new(984, 660)
}

wclap_page::export_plugin!(crate::CLAP_ENTRY, page_setup);
```

The first argument is the plugin's `clap_plugin_entry`. The second says what the module does for the page: the editor's first size, a folder of the user's
files, and a `PageExtension` for messages of the port's own. It gets the `clap_plugin`. Without it the plugin has no editor.

## What the plugin has to do

- **Parameters and `clap.state`.** Both are needed. The page gets the module's state when it opens and after each load.
- **Changes in the editor.** The page collects automation events after `request_flush()` or `request_process()`. They reach the module as they are, with
  their gestures. What the editor changes without an event does, too: each
  picture the page compares all values, and one that changed on its own goes to the module but not to the host. If the plugin says `mark_dirty()` or
  `params.rescan()` with values, for a new preset, a name, a loaded bank, the page sends the whole state instead, and the module tells the host.
- **`clap.gui`.** The page calls `create()` for X11, `set_parent()` and `show()`, so the code for Linux is the one to keep. The parent's number means nothing.
  `raw-window-handle` has no type for this: return `RawWindowHandle::Web(WebWindowHandle::empty())` for Emscripten.
- **Threads.** The module's wrapper calls the plugin as a host does. Many plugins of this kind call the host's main-thread functions from `process()` or lock a
  mutex there: look for `rescan`, `mark_dirty`, `lock()` and `log::`.

## iced

iced 0.8 draws through iced_glow. Take `iced_baseview` and `iced_audio` with `glow`, without `wgpu`.

- **Colours.** iced counts on `GL_FRAMEBUFFER_SRGB`, which WebGL lacks. The patch draws into a framebuffer object with an sRGB format, with the multisampling
  the plugin asks for, up to what the browser has, and copies it to the canvas.
- **Unchanged pictures.** With `always_redraw` an editor draws at each refresh of the screen. The patch compares what it is about to draw with the last
  picture and leaves the canvas alone if it is the same.
- **Futures.** `Command`s with a future work: iced_baseview asks them once for each picture. A future for a dialog can wait for its answer, as OctaSine's
  `wclap/src/page.rs` does. They must not block.
- **Icons.** iced_graphics has a font for the arrow of a pick list and the tick of a checkbox, without a licence of its own. The patch has these two shapes drawn anew.
  Lato, the default font, is under the OFL and is in the page, too: name it in `port.toml`.
- **WebAssembly.** iced's crates take each WebAssembly for one with wasm-bindgen. `nih_crates.py` changes these conditions in the crates of its list
  `WITHOUT_BROWSER`.
- **Text fields** get no keys from OctaSine, which asks for text in a dialog of its own (`ask_text()`). iced's text input is **untested**.
