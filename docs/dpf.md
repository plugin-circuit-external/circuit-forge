# Porting a DPF plugin

DPF (DISTRHO Plugin Framework) plugins build as WCLAPs with their own editor: DGL, NanoVG and image widgets draw through
WebGL in the page. Read [PORTING.md](../PORTING.md) first, this is only what is special about DPF.

Everything here was tried with DPF commit `461ea6d45d842d273ae4d53ad5490e43459419cc` (the one in Cardinal 26.02), Emscripten
7.0.0 and wasi-sdk 34, on two plugins: Cardinal Synth and [examples/dpf-example](../examples/dpf-example). In headless
Chromium, Firefox and WebKit on macOS. What nobody tried is marked **untested**. Dragonfly Reverb (four plugins) has DPF
`4238e1c`.

## What the kit has

| File | What it does |
| --- | --- |
| `cmake/circuit-forge-dpf.cmake` | `circuit_forge_dpf_module()` and `circuit_forge_dpf_editor()`. No DPF Makefiles or CMake files are used |
| `modules/wclap_dpf/plugin.cpp` | `DISTRHO::Plugin` to CLAP, instead of `DistrhoPluginMain.cpp`. Follows DPF's own `DistrhoPluginCLAP.cpp`: same ids, ranges, ports and state format |
| `modules/wclap_dpf/plugin.h` | `PageExtension`: the module's end of your own messages |
| `modules/wclap_dpf/editor.cpp` | `DISTRHO::UI` in the page, instead of `DistrhoUIMain.cpp` |
| `modules/wclap_dpf/editor.h` | `sendToPlugin`, `receiveFromPlugin`: the page's end of your own messages |
| `modules/wclap_dpf/page/` | the page: `index.html` (replaceable) and `webclap-dpf.js` (WebGL context, frames, messages) |
| `patches/dpf-<commit>-gles.patch` | fixes for DGL's GLES and web code, one for each DPF version that differs there. The one that fits is applied to a copy in the build folder |
| `modules/wclap_dpf/gl1.h` | `glColor4f` for UIs that call it themselves |
| `modules/wclap_core/memfs.*` | optional files in memory for modules that read resources by path: `circuit_forge_memfs()` |
| `examples/dpf-example/` | small plugin with everything a plain port needs; also a test of the kit |

## A plain port

Needs in the plugin: its DPF submodule, and inside that `dgl/src/pugl-upstream` (a submodule of DPF).

1. `DistrhoPluginInfo.h` needs `DISTRHO_PLUGIN_HAS_UI 1`, `DISTRHO_PLUGIN_WANT_DIRECT_ACCESS 0` and `DISTRHO_PLUGIN_CLAP_ID`.
   If the plugin has no CLAP id yet, choose one and never change it. Don't change parameters, names or states. If the
   original can't stay as it is, put a copy into `wclap/` and pass that folder as `INFO`.
2. `wclap/CMakeLists.txt`, the example's with a plugin's own DPF:

```cmake
cmake_minimum_required(VERSION 3.25)
project(my-plugin VERSION 1.0.0 LANGUAGES C CXX ASM)

set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_EXPORT_COMPILE_COMMANDS ON)
set(CIRCUIT_FORGE "${CMAKE_CURRENT_LIST_DIR}/../../circuit-forge" CACHE PATH "circuit-forge checkout")

set(SRC "${CMAKE_CURRENT_LIST_DIR}/../src")
set(CIRCUIT_FORGE_DPF "${CMAKE_CURRENT_LIST_DIR}/../dpf")
include("${CIRCUIT_FORGE}/cmake/circuit-forge-dpf.cmake")

set(BUNDLE "${CMAKE_BINARY_DIR}/my-plugin.wclap")
if(EMSCRIPTEN)
    add_executable(my_editor "${SRC}/UI.cpp") # and artwork
    circuit_forge_dpf_editor(my_editor BUNDLE "${BUNDLE}" INFO "${SRC}")
else()
    add_executable(my_module "${SRC}/Plugin.cpp") # and DSP
    target_compile_definitions(my_module PRIVATE WCLAP_DPF_VERSION="${PROJECT_VERSION}"
        WCLAP_DPF_DESCRIPTION="One line for the host's list")
    circuit_forge_dpf_module(my_module BUNDLE "${BUNDLE}" INFO "${SRC}")
endif()
```

3. `scripts/build-port.sh ../my-plugin`, then `scripts/check-port.sh`. The three screenshots in `build/checks/my-plugin/` must
   exist and show the editor.
4. Move every knob type, scroll, click what sets a state, reopen the editor, and look at it at 100 % and 200 % scaling.

The page's canvas has the size of `DISTRHO_UI_DEFAULT_WIDTH` and `_HEIGHT`. Set both: without them the host gets 640 x 480
until the UI reports its size (**untested**).

Several plugins from one repository, as in Dragonfly Reverb, are several bundles, built one after the other from the same
`wclap/CMakeLists.txt`: `scripts/build-port.sh <port> <name>` passes the name as `CIRCUIT_FORGE_BUNDLE`. The workflow's `name` takes
all names, separated by spaces, and shares them out among up to 8 jobs; `wclap/port.toml` has a `[bundle.<name>]` for each with its title and description. They
are released together.

The example builds with `DPF=<DPF checkout> scripts/build-port.sh examples/dpf-example`.

## How things travel

Module and page are two programs that share no memory. They exchange the frames of `modules/wclap_juce/protocol.h` through
`clap.webview`. The plugin's code sees DPF's normal calls:

| Plugin code | Way |
| --- | --- |
| `setParameterValue`, `editParameter` in the UI | frame `param` or `gesture`, lock-free queue, audio thread (or `flush`): sets the value and tells the host |
| host automation, output parameters | marked on the audio thread, sent to the page by the main thread's 16 ms timer, `parameterChanged` |
| `setState` in the UI | frame `state` (key and value), `Plugin::setState` on the module's main thread, host's session marked as changed |
| `sendNote` in the UI | frame `midi`, queue, first sample of the next block (**untested**) |
| page opens | page sends `hello`; the answer has all parameters and states. Only then the UI object is made, and gets `parameterChanged` and `stateChanged` for each |
| host loads a session | the same answer again to the open page |

- Values are plain values, not 0..1. CLAP parameter ids are DPF's parameter indices.
- As in DPF, `setState` runs on the main thread while `run()` may run at the same time: the plugin has to cope.
- With `DISTRHO_PLUGIN_WANT_FULL_STATE` the values come from `getState` when saving, otherwise from the last `setState`.
- `requestParameterValueChange` and programs (stored in the state only, as in DPF's CLAP) are written but **untested**.

**Own messages.** For anything else (meters, scopes, file contents) use frame types from 64 (`protocol::firstPluginType`):

```cpp
// module
struct Extension : wclap_dpf::PageExtension
{
    explicit Extension(DISTRHO_NAMESPACE::Plugin& p) : plugin(static_cast<MyPlugin&>(p)) {}
    void receive(uint8_t type, const uint8_t* data, size_t size, const Send& send) override; // from the page
    void update(const Send& send) override { send(64, plugin.meter, sizeof(plugin.meter)); }  // about 30 times a second
    MyPlugin& plugin;
};
std::unique_ptr<wclap_dpf::PageExtension> wclap_dpf::createPageExtension(DISTRHO_NAMESPACE::Plugin& p)
{
    return std::make_unique<Extension>(p);
}

// editor
void wclap_dpf::receiveFromPlugin(uint8_t type, const uint8_t* data, size_t size); // the UI exists by then
wclap_dpf::sendToPlugin(65, data, size);
```

This is a sketch: the working code is Cardinal's `wclap/dsp/RackSync.cpp` and `wclap/editor/RackSync.cpp`. All of it runs on
the main threads. What `update` reads from the audio thread has to be atomic or go through a lock-free queue.

## Plugins with DISTRHO_PLUGIN_WANT_DIRECT_ACCESS

Their UI calls `getPluginInstancePointer()` and reads the DSP object. That can't work here, so the kit stops with an `#error`
until the define is 0; the UI code that used the pointer then no longer compiles, which gives you the list of what to replace.
Look at what each use needs:

- **Reads a few values** (level, waveform, voice count): send them from `PageExtension::update` and keep a copy in the UI. Or use an
  output parameter, but only if the original has it: new parameters change the plugin for hosts.
- **Calls functions of the DSP** (load a sample, reset): send a message and do it in `PageExtension::receive`.
- **Shares a whole model** (Cardinal): the page has its own copy of the model that never processes, and both sides send
  differences. Give every full replacement (session, preset) a number and ignore edits that carry an old one, otherwise a
  late message changes the new session.

Check `#if DISTRHO_PLUGIN_WANT_DIRECT_ACCESS` in the plugin too: with 0 it may drop features that would work here. Cardinal lost
menu entries that way.

## The OpenGL window

DPF has a web backend: pugl's `dgl/src/pugl-extra/wasm.c` makes the context with EGL, which Emscripten maps to WebGL. The kit builds
DGL's `OpenGL3.cpp` for OpenGL ES 2, so the page needs WebGL 1. `UI gles3` selects ES 3 and WebGL 2 (**untested**).

- **Canvas.** DPF expects `<div id="wrapper"><canvas id="canvas" tabindex="0"></canvas></div>`. One window per page. A page of
  your own (`PAGE wclap/index.html`) needs these two and `startWebclapDpf()`.
- **Context.** `webclap-dpf.js` asks for one without alpha, because an editor is opaque: otherwise the page shines through
  translucent drawing.
- **Frames.** `UI::uiIdle` and drawing run in `requestAnimationFrame`. In a hidden page a timer runs them a
  few times a second at most, so that messages still get answers. DGL draws only after `repaint()`.
- **Input.** DPF puts its handlers on the canvas (mouse, wheel, keys, focus, touch). Dragging goes on outside of the page. The page
  takes all keys except F5, F12 and Ctrl or Cmd with R, W, T, L, Q, N. Touch is DPF's own code, **untested**.
- **Text.** `onCharacterInput` gets whole characters, also those typed with AltGr or Option and those of an input method. On a Mac the UI
  sees Cmd as Ctrl. Ctrl or Cmd with V comes with the browser's paste event: the UI gets the key once `getClipboard()` has the text. Pasting
  from a menu gives only what was copied or pasted in the editor before.
- **Resize.** With `DISTRHO_UI_USER_RESIZABLE 1` the UI follows the page. When the UI calls `setSize`, the page asks the host for that
  size in CSS pixels. With 0 the size is the UI's own and the host is told once.
- **High DPI.** `getScaleFactor()` is `devicePixelRatio`, the canvas has physical pixels, and mouse positions are physical too, as DPF
  does it on a desktop. Three kinds of UI:
  1. scales itself by `getScaleFactor()` (Cardinal): sharp, nothing to do;
  2. `UI(width, height, true)`: DGL scales everything (the example): right size, NanoVG text a little soft;
  3. ignores the factor: half as large at 200 %. Pass `startWebclapDpf({highDpi: false})` in a page of its own: the browser enlarges
     the picture, right size, soft.

  Moving to a screen with another factor sends the UI a resize (**untested** on real screens).
- **Lost context.** Browsers can take a context away. DGL can't rebuild its textures, so the page loads again when it gets one back. The
  state is in the module: nothing is lost except what only the page knew (scroll position, open menus).
- **Files the UI ships.** Artwork compiled into C++ arrays works. For files use `--preload-file <folder>@/resources` in the editor's
  link options and `getResourcePath()`, which returns `/resources`.
- **File dialog.** Define `DGL_USE_FILE_BROWSER` and `openFileBrowser` opens the browser's own dialog. The file is copied into the page's
  memory and the UI gets a path there. The module can't open this path: send the contents as a message.
- **NanoVG framebuffers** (`nvgluCreateFramebuffer`) need the define `DGL_USE_NANOVG_FBO`.

## What had to change in DPF

`patches/dpf-<commit>-gles.patch`. Lines are those of the unchanged file in DPF `461ea6d`.

| Where | Problem | Change |
| --- | --- | --- |
| `dgl/src/NanoVG.cpp`, `endFrame` | NanoVG ends with `glUseProgram(0)` (`nanovg_gl.h:1398`), and images and rectangles after it draw without a shader | puts back the program that was bound before |
| `dgl/src/OpenGL.cpp`, `loadFromMemory` | BGR images are converted once for each address, so new contents in the same memory never showed (Dragonfly's spectrogram) | converts again after each `loadFromMemory` |
| `dgl/src/Window.cpp`, `setGeometryConstraints` | with automatic scaling the window was enlarged twice at 200 % | only the drawing's scale factor is set |
| `dgl/src/ImageBaseWidgets.cpp:424` and `:432` | with automatic scaling the mouse position was divided by the scale factor twice: an `ImageKnob` turned half as far at 200 % (the original too) | divided once |
| `dgl/src/OpenGL3.cpp:460` and `:711` | GLES has no `CLAMP_TO_BORDER`, so nothing was set. WebGL 1 shows a texture whose sides aren't powers of two only with `CLAMP_TO_EDGE` | sets `CLAMP_TO_EDGE` |
| `dgl/src/OpenGL3.cpp:755` | rotation of `ImageKnob` was a `TODO` in the OpenGL 3 variant | computes the turned corners as the OpenGL 2 variant does |
| `dgl/src/OpenGL3.cpp:793` | a knob switched blending off for everything after it | removed |
| `dgl/src/OpenGL3.cpp:982` | blending was not on for the first image; widgets were too small with automatic scaling | blending on, size divided by the automatic scale factor |
| `dgl/src/pugl-extra/wasm.c:228` and `:302` | only ASCII without Alt was text: no "ä", no "@" on a German keyboard | the page's script finds the text and calls `wclap_dpf_text` |
| `dgl/src/pugl-extra/wasm.c:1097` | `getClipboard()` knew only what the editor itself had copied, and not its size | the page's script calls `wclap_dpf_paste` with the paste event's text |
| `dgl/src/pugl-extra/wasm.c:641` | Emscripten no longer fills `canvasX/Y` of wheel events: always 0 | `clientX/Y`, times the scale factor |
| `dgl/src/pugl-extra/wasm.c:662` | `deltaMode` was ignored: a mouse wheel in Firefox counts lines | a line is 33 pixels, a page 800 |

These are bugs of DPF's GLES variant and could go upstream. A person decides that.

**Another DPF version.** The plugin's own DPF is used, since its version is part of the plugin. If the patch doesn't fit, configuring stops.
Then apply one by hand to a copy and save the result as `patches/dpf-<commit>-gles.patch`: configuring takes the one that fits. Older versions may also lack what `editor.cpp`, `plugin.cpp` and the file list in the CMake function expect
(for example `OpenGL3.cpp`). All versions but the two above are **untested**.

## Not supported

- `DISTRHO_PLUGIN_WANT_DIRECT_ACCESS 1`, see above.
- UIs that call old OpenGL themselves (`glBegin`, `glVertex2f`, `glEnd`): GLES doesn't have them, compiling fails. Only `glColor4f` before
  `Rectangle::draw(context)` works.
- States that are file names (`kStateIsFilenamePath`, `requestStateFile`): the page warns in its console and returns false. Read
  the file in the page and send its contents.
- Cairo and Vulkan UIs, external and embedded foreign windows, web views in the UI, more than one window.
- CV ports aren't announced (DPF's CLAP doesn't either). SysEx and MIDI events longer than 3 bytes are dropped.
- `getSpecialDir()` returns `/tmp/`, which exists only while the module runs, and only with `circuit_forge_memfs`.
- The CLAP menu, `requestMIDI` and DPF's other standalone functions return false.

## Problems and fixes

| Symptom | Cause | Fix |
| --- | --- | --- |
| "has a ui/ folder, but the module offers no editor" | `DistrhoPluginChecks.h:225` sets `DISTRHO_PLUGIN_HAS_UI` to 0 when `HAVE_DGL` is missing, as in the module's build | `plugin.cpp` keeps the plugin's own value as `WCLAP_DPF_HAS_PAGE` |
| Image knobs invisible, everything else is there | three causes: no shader program after NanoVG, repeating textures of odd sizes, blending off | the patch |
| "drawing failed: ... INVALID_OPERATION" in the check | a call WebGL refused: what it should have drawn is missing | compare the screenshot with the original's; open the page in Chromium, whose console names the call |
| Knobs don't turn | the `TODO` in `OpenGL3.cpp` | the patch |
| Wheel does nothing, or acts in the top left corner | `canvasX/Y` are 0 | the patch |
| UI half as large on a high-DPI screen | it ignores `getScaleFactor()` | `highDpi: false`, or the third argument of `UI()` |
| Page background shines through | WebGL blends the canvas with the page | context without alpha |
| File dialog opens once, never again after "Cancel" | DPF waits for `onchange`, which browsers don't send for "Cancel" | `webclap-dpf.js` handles the `cancel` event |
| `color.hpp`, `window.hpp` of the plugin not found or wrong | on file systems that ignore case, DGL's `Color.hpp` is found first | the kit adds `dgl` last, with `-idirafter` |
| Many undefined GL names in `OpenGL3.cpp` | needs `DGL_OPENGL`, `DGL_USE_OPENGL3`, `DGL_USE_GLES` and `DGL_USE_GLES2` together | the kit sets them |
| Host hangs when it loads a state | the plugin takes a lock and calls code that takes it again. | sample the hanging host process, then break up the lock (Cardinal's `dsp/patch.cpp`) |
| "state changed in a round trip" | the plugin saves in an order that depends on what was loaded before | save in a fixed order |
| Build folder's path is in the binary | `__FILE__` in DPF's assertions | the kit maps it with `-ffile-prefix-map` |
| Garbage or half pictures after the browser took the context | textures are gone | the page loads again |
| Page log: `unsupported import wasi_snapshot_preview1.poll_oneoff` | the plugin sleeps (`sleep_for`), and our test page's host doesn't. The call returns at once | harmless in Cardinal. Check that nothing depends on the pause |

A plugin that keeps no notes and would take controllers 120 and 123 for the user's, such as a recorder of controllers, defines
`WCLAP_DPF_NO_SOUND_OFF`: then it doesn't get them after a reset.
