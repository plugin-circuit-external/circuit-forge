# circuit-forge

Builds audio plugins as WCLAPs: one threaded `module.wasm` per plugin, for native hosts and any web page, plus the
editor as a web page next to it.

```
scripts/fetch-toolchains.sh                         # compilers, JUCE, CLAP, pinned, about 3 GB
scripts/build-port.sh ../ripplerx                   # -> build/bundles/ripplerx.wclap
scripts/check-port.sh build/bundles/ripplerx.wclap  # PASS or FAIL, one line per check
```

Needs CMake 3.28, Ninja and Python 3. The check on Linux also needs what the bridge opens windows with
(`pkg-config libgtk-3-dev libwebkit2gtk-4.1-dev`), and `perl`. Build releases on Linux: wasi-sdk's own libraries differ
in a few bytes between systems. `check-port.sh` builds against a [wclap-bridge](https://github.com/plugin-circuit/wclap-bridge)
checkout in `../wclap-bridge` (or `WCLAP_BRIDGE`) and uses Playwright's browsers (`npx playwright install` in
`tools/web-check`).

| Folder | Contents |
| --- | --- |
| `cmake/` | toolchain files and the functions a port calls: `circuit_forge_module()`, `circuit_forge_editor()` |
| `modules/wclap_core/` | the thread-attach shim, linked into every module |
| `modules/wclap_juce/` | JUCE `AudioProcessor` to CLAP, and JUCE editors in a web page, with OpenGL on WebGL 2: [docs/juce-opengl.md](docs/juce-opengl.md) |
| `modules/wclap_dpf/` | DPF `Plugin` to CLAP, and DPF editors (DGL, NanoVG) on WebGL in a web page: [docs/dpf.md](docs/dpf.md) |
| `modules/wclap_nih/` | NIH-plug plugins (Rust) to CLAP, and their VIZIA or egui editors on WebGL in a web page: [docs/nih-plug.md](docs/nih-plug.md). The same for other Rust plugins with a CLAP of their own, also with iced: [docs/rust-clap.md](docs/rust-clap.md) |
| `modules/wclap_page/` | an interface for plugins that have none, with a live view of sound or MIDI, for any CLAP plugin: [docs/page.md](docs/page.md) |
| `modules/wclap_iplug/` | iPlug2 plugins to CLAP, and their IGraphics editors (NanoVG) on WebGL in a web page: [docs/iplug2.md](docs/iplug2.md) |
| `modules/wclap_gin/` | JUCE plugins on Roland Rabien's Gin (SocaLabs' synthesizers), with presets and oscilloscope: [docs/gin.md](docs/gin.md) |
| `modules/wclap_vst3/` | plugins on Steinberg's VST 3 SDK to CLAP, and their VSTGUI editors on a canvas in a web page: [docs/vst3.md](docs/vst3.md) |
| `patches/` | JUCE 8.0.18, DPF, the VST 3 SDK with VSTGUI, and the crates of NIH-plug, VIZIA, egui and iced (`rust/`) for WebAssembly |
| `docs/` | OpenGL editors in JUCE, pages of a port's own, DPF, NIH-plug, other Rust plugins, iPlug2, the VST 3 SDK, very large plugins |
| `test-host/` | a web page that hosts a bundle in one audio worklet |
| `tools/` | what `check-port.sh` runs |

## A port

A fork of the plugin with a `wclap/` folder, whose `CMakeLists.txt` includes `cmake/circuit-forge.cmake` (or
`circuit-forge-juce.cmake`) and is configured twice, for the module and for the editor. Examples: RipplerX (JUCE),
Signalsmith Basics (no JUCE, HTML editor), OB-Xf (JUCE with themes and presets), Six Sines (its own CLAP, so `wclap/module.sh` builds the module).

How to do one: [PORTING.md](PORTING.md).

## Rules

- `process` never waits, locks, allocates or calls the host's main-thread functions. Messages to the page, timers and
  state belong to the main thread.
- On a page that isn't cross-origin isolated, threads can't start and everything shares the audio worklet. A plugin
  has to run without its own threads or say that it can't.
- A port must not need our bridge: it runs in every WCLAP host. The original wclap-bridge doesn't load modules with C++
  exceptions yet, so set `CIRCUIT_FORGE_EXCEPTIONS` to `OFF` for plugins that need none.

## Licence: use it, also commercially

The kit is under the [MIT licence](LICENSE). Build your own plugins with it, open or closed source, free or paid, and learn
or copy from it as you like. We want developers to ship their products as WebCLAPs. You only keep the licence text with
copies of the kit's code, also with the parts that end up in your plugin.

What you build on has its own terms:

- **JUCE plugins.** Our JUCE code (`modules/wclap_juce/`) is MIT, but it does nothing without JUCE, and JUCE isn't ours: use it
  under the AGPLv3 or a [commercial JUCE licence](https://juce.com/get-juce/), as for any other JUCE plugin. The same
  applies to our patch for JUCE and to the short pieces adapted from JUCE in `native/files.cpp` and
  `juce_opengl_wclap.cpp`.
- **DPF plugins.** DPF is under the ISC licence, which allows commercial use. `modules/wclap_dpf/plugin.cpp` and our patch
  contain parts of it (`licenses/DPF-ISC.txt`).
- **NIH-plug plugins.** NIH-plug is under the ISC licence, too, but its VST3 bindings are under the GPL: our modules leave them out.
  `modules/wclap_nih/rust/nih_plug_vizia` has parts of nih_plug_vizia, `nih_plug_egui` beside it of nih_plug_egui. The patches in `patches/rust` have the licences of their crates.
- **Gin plugins.** Gin is under the BSD 3-Clause licence, which allows commercial use. `modules/wclap_gin/gin` has changed copies of its files
  (`modules/wclap_gin/gin/LICENSE`). JUCE's terms apply as above.
- **iPlug2 plugins.** iPlug2 is under a zlib-like licence, which allows commercial use. The kit has no copy of it: a port builds against the one of the plugin.
- **VST 3 SDK plugins.** The SDK is under MIT from 3.8.0 on, VSTGUI under BSD-3-Clause; `scripts/fetch-vst3.sh` gets both, and the kit has only a
  patch for them. We use neither the VST logo nor the name for a plugin. VST is a registered trademark of Steinberg Media Technologies GmbH.
- **[open-webclap](https://github.com/andremichelle/open-webclap)**, MIT: parts of `modules/wclap_juce/`, `test-host/` and the JUCE
  patch come from it (`licenses/open-webclap-MIT.txt`).
- **Every bundle** lists what is inside and under which licence, written from the build: see [docs/metadata.md](docs/metadata.md).
- **Plugins we ported** keep the licence of their authors, often the GPL. The kit changes nothing about that.
