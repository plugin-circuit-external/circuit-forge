# Porting a NIH-plug plugin

NIH-plug plugins (Rust) build as WCLAPs with their own VIZIA or egui editor, which draws through femtovg or egui_glow on WebGL 2 in the page. Read
[PORTING.md](../PORTING.md) first, this is only what is special about them.

Tried with Polarity SC Dark (`plugin-circuit-external/polarity-sc-dark`) and Spectrata, both with a vendored NIH-plug and VIZIA
`patched-2024-05-06`, with MIDI Curves, a note effect with NIH-plug `28b149e` from git and egui 0.31, and with Subhoofer and egui 0.33, in Chromium, WebKit and Firefox on macOS. iced editors
with NIH-plug, plugins without an editor and polyphonic modulation are **untested**.

| Part | What it does |
| --- | --- |
| `cmake/circuit-forge-nih.cmake` | `circuit_forge_nih_module()` and `circuit_forge_nih_editor()`. They run Cargo |
| `scripts/fetch-rust.sh` | The pinned Rust with both targets, in `.rust` or `CIRCUIT_FORGE_RUST`. `build-port.sh` and CI run it for these ports only |
| `scripts/nih_crates.py` | Copies and patches the crates, writes the manifest and the lock file Cargo gets |
| `patches/rust/<name>.patch` | For nih_plug, nih_plug_vizia, vizia, baseview, femtovg, nih_plug_egui, egui-baseview |
| `modules/wclap_nih/plugin.cpp` | Wraps NIH-plug's own CLAP in one with `clap.webview/3`: the page, messages, gestures |
| `modules/wclap_nih/editor.cpp`, `page/` | The page's end: a second copy of the plugin, without audio, with the real editor |
| `modules/wclap_nih/rust/wclap_nih` | For the port's Rust code: messages of its own, the user's files, dialogs, downloads. Most of it comes from `wclap_page` beside it, which plugins without NIH-plug use alone: [rust-clap.md](rust-clap.md) |
| `modules/wclap_nih/rust/nih_plug_vizia` | `nih_plug_vizia` in both halves: the real one in the page, only `ViziaState` in the module |
| `modules/wclap_nih/rust/nih_plug_egui` | The same for `nih_plug_egui` and `EguiState`. The package is `wclap_nih_egui` |
| `modules/wclap_nih/rust/open` | the crate `open` for a page: a new tab |

## The port's `wclap/`

`CMakeLists.txt`, as Polarity SC Dark's:

```cmake
include("${CIRCUIT_FORGE}/cmake/circuit-forge-nih.cmake")
set(RUST LIBRARY my_plugin PLUGIN "${CMAKE_CURRENT_LIST_DIR}/../plugin" FRAMEWORK "${CMAKE_CURRENT_LIST_DIR}/../framework")
add_executable(my-plugin)
if(EMSCRIPTEN)
    circuit_forge_nih_editor(my-plugin BUNDLE "${BUNDLE}" ${RUST})
else()
    circuit_forge_nih_module(my-plugin BUNDLE "${BUNDLE}" ${RUST})
endif()
```

`PLUGIN` is the crate's folder, `FRAMEWORK` the folder with `nih_plug` and `nih_plug_vizia`. Leave it out for a
plugin that takes them from git: `nih_crates.py` downloads the revision in its `Cargo.lock`.

`Cargo.toml` is the manifest for WebAssembly, a `staticlib` with the plugin's own `lib.rs`. `@PORT@` is the checkout, `@CRATES@` the folder
with the patched crates. Leave out `standalone`, `vst3`, `assert_process_allocs` and what only desktops have (`rfd`, `directories`). Versions come
from the original's `Cargo.lock`: the build stops if Cargo would choose another one. `FEATURES` in `CMakeLists.txt` turns on features of this manifest,
for each half its own.

`src/` holds the port's Rust code. The plugin's `lib.rs` includes it with `#[path]`, only for WebAssembly:

- `module.rs` takes the place of the plugin's `editor.rs` on `target_os = "wasi"`. It ends in `nih_plug_vizia::create_page_editor()`.
- `page.rs`, on `target_os = "emscripten"`, feeds the editor what the audio thread would give it, and sends its requests to the module.
- `messages.rs` is what both say to each other. Types from `FIRST_PLUGIN_TYPE` (64) are the port's.

Parameters, the state, persisted fields and the user's files (`sync_folder()` and the module's folder) need no code in the port.

A state can hold any number. The patch keeps parameters within their ranges when one is loaded, and leaves out what isn't a finite number or a variant of
an enum. Loading doesn't wait for `process()`, as in the original: a parameter read twice in a block can have two values.

## What to look for in the plugin

| In the plugin | In the page |
| --- | --- |
| `std::time::Instant` in what VIZIA gets, as for `schedule_emit()` | VIZIA's own `Instant`, from `nih_plug_vizia::vizia::prelude`. In a page it is another type |
| `thread::spawn`, `sleep` or a wait in an editor's event | There is one thread and it must not wait: `page::every_frame()`. `cx.spawn` runs its closure at once |
| `rfd::FileDialog` to save under a new name | `page::ask_file_name()`, which refuses illegal names and says when a file would be replaced |
| `rfd::FileDialog` to export | `page::save_file()`, a download |
| `rfd::FileDialog` to open | `page::pick_files()`, right after a click: the browser's own dialog |
| `tinyfiledialogs::input_box` | `page::ask_text()` |
| `directories` | A folder in memory, kept by the module |
| `triple_buffer`, atomics the audio thread fills | Fill them in `page.rs` from messages |
| `nih_export_vst3!`, `impl Vst3Plugin` | `#[cfg(not(target_family = "wasm"))]` |

## egui

`module.rs` ends in `nih_plug_egui::create_page_editor()`. egui itself needs no change: glow knows Emscripten, and egui_glow takes the context for OpenGL ES 3. The
patch for egui-baseview has the clipboard and links. egui's default fonts have four licences, which `port.toml` names with `files = […]`, as MIDI Curves' does.

`create_egui_editor()` keeps its state between openings, and a page is a new program each time: what only that state holds starts anew.

An editor that writes into something `process()` reads, as MIDI Curves' curve tables, does so in the page only. `module.rs` has to do the same when the
persisted field changes: compare it in `update()` and `closed()`.

## MIDI

`AUDIO_IO_LAYOUTS` is `&[]` for WebAssembly in a note effect. The audio thread doesn't wait while a state is loaded and the plugin initialized again; the notes and
controllers of these blocks come with the next one, at its start.

## How it works

- **Module.** NIH-plug's CLAP wrapper runs unchanged but for the patch: `nih_plug_clap_entry()` instead of an exported static, which rustc
  doesn't export from a static library for Emscripten, background tasks on the main thread, and `try_lock` where it would wait: `parking_lot` can't
  wait on WebAssembly.
- **Editor.** `editor.cpp` loads the same plugin in the page through the same CLAP. The editor's changes go to the module as exact plain values;
  persisted fields as JSON. A gesture that is open when the page closes is ended by the module.
- **baseview** has an Emscripten backend: one window, the page's canvas, pictures and input called by `webclap-nih.js`.
- **Input order.** VIZIA queues events, but reads modifiers and the captured view when it handles them. The page draws once before a change of
  modifiers and a mouse button, so that a quick click or shortcut means what it does natively.
- **Exceptions.** Rust's library for Emscripten has landing pads of the older kind, the C++ code of the newer. Browsers refuse a module with both, so
  the link translates them (`--translate-to-exnref`).
- **Two versions of a crate.** Cargo's `[patch]` has room for one per version, so `nih_crates.py` takes the one the editor needs.

## Another version

If a patch doesn't fit, configuring stops. Apply it by hand to a copy and save the result as `patches/rust/<name>-<anything>.patch`: the first that
fits completely is taken. `egui-baseview-0.7.patch` is that for egui 0.33. `nih_plug-locked-buffers.patch` is that for Spectrata, whose `process()` locks the plugin before it makes the buffers. A change
to one of the two belongs in the other, too.

A plugin's framework folder can have its own version of a crate from VIZIA's repository, as Spectrata's `vizia_baseview`. It takes the place of the one in
the repository. The build stops if Cargo leaves a patched crate unused.

## Limits

- `assert_process_allocs` works in native debug builds only, so nothing in a WebCLAP notices an allocation in `process`. Polarity SC Dark's was checked with a module that
  counts them (`-Wl,--wrap=malloc` and so on), with the editor open: a feature the editor starts, curve matching, allocated on the audio thread.
- Two Rust builds with LTO: about 2 GB of memory at most.
- The host's scale isn't used, the browser's `devicePixelRatio` is.
- Two very fast synthetic clicks within one picture aren't a double click. People's are.
- Paste is the browser's paste event, so it works with the keyboard only.
