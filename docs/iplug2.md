# Porting an iPlug2 plugin

iPlug2 plugins build as WCLAPs with their own editor: IGraphics draws with NanoVG on WebGL in the page. Read
[PORTING.md](../PORTING.md) first, this is only what is special about iPlug2.

Tried with one plugin, Neural Amp Modeler 0.8.2, which has its own fork of iPlug2 (`de5a4fb14`), Emscripten 7.0.0 and wasi-sdk 34,
in headless Chromium, Firefox and WebKit on macOS. What nobody tried is marked **untested**.

## What the kit has

| File | What it does |
| --- | --- |
| `cmake/circuit-forge-iplug.cmake` | `circuit_forge_iplug_module()` and `circuit_forge_iplug_editor()`. No iPlug2 projects, makefiles or CMake files are used |
| `modules/wclap_iplug/IPlugWebClap.h` | `iplug::Plugin` in both programs, instead of `IPlugVST3` and the like |
| `modules/wclap_iplug/IPlug_include_in_plug_*.h` | found before iPlug2's files of these names, so the plugin's sources stay as they are |
| `modules/wclap_iplug/plugin.cpp` | the module: the plugin as a CLAP. Ids, ranges and state are those of iPlug2's own CLAP |
| `modules/wclap_iplug/editor.cpp` | the page: the same plugin once more, without sound, with its IGraphics |
| `modules/wclap_iplug/IGraphicsWeb.*` | instead of iPlug2's `IGraphicsWeb` and `IPlugPaths.cpp`: files, menus, text fields, tooltips, message boxes |
| `modules/wclap_iplug/page/` | the page: `index.html` (replaceable) and `webclap-iplug.js` (mouse, keys, files, frames) |

An iPlug2 plugin is one class with sound and editor in it. The module is built with `NO_IGRAPHICS`, so what the class does with
IGraphics has to be inside `#ifndef NO_IGRAPHICS`; `#if IPLUG_EDITOR` and `#if IPLUG_DSP`, as in iPlug2's examples, work too.
`WCLAP_IPLUG` is defined in both programs.

## A plain port

```cmake
set(CIRCUIT_FORGE_IPLUG "${ROOT}/iPlug2") # the plugin's own
include("${CIRCUIT_FORGE}/cmake/circuit-forge-iplug.cmake")
add_executable(my_plugin "${SRC}/MyPlugin.cpp") # and DSP: the same sources in both
if(EMSCRIPTEN)
    file(GLOB resources "${SRC}/resources/fonts/*" "${SRC}/resources/img/*")
    circuit_forge_iplug_editor(my_plugin BUNDLE "${CMAKE_BINARY_DIR}/my-plugin.wclap" INFO "${SRC}" RESOURCES ${resources})
else()
    circuit_forge_iplug_module(my_plugin BUNDLE "${CMAKE_BINARY_DIR}/my-plugin.wclap" INFO "${SRC}")
endif()
```

`INFO` is the folder of `config.h`. `CLAP_FEATURES`, `CLAP_DESCRIPTION`, `CLAP_MANUAL_URL` and `CLAP_SUPPORT_URL` can be defined as for
iPlug2's own CLAP. iPlug2's other submodules and downloaded libraries (Skia) aren't needed.

## What goes between the two

- Parameters: by themselves. `OnParamChange()` of the module runs on the audio thread, also for the editor's knobs.
- `SendControlValueFromDelegate()`, `SendControlMsgFromDelegate()` and `SendArbitraryMsgFromDelegate()` of the module arrive at the page's
  controls. So `ISender` in `OnIdle()` works as always.
- `SendArbitraryMsgFromUI()` calls `OnMessage()` of both plugins. `SendMessageToModule()` calls only the module's.
- When the page opens, and after the host has loaded a state, it gets the module's state and calls `UnserializeState()`, then
  `OnUIOpen()` or `OnRestoreState()`.
- What the module sends while it is in `OnMessage()` or `UnserializeState()` is dropped: the page's plugin does the same itself.

## Files

`PromptForFile()` opens the browser's dialog. What was chosen is then in the page and in the module below `/files/`, and the completion
handler gets the first file and its folder. So that a list of the folder's files has something to show, several can be chosen at once.
The handler runs in the page only: send the path on with `SendMessageToModule()` when the page's plugin could read the file.
A session carries the files that the module's `ListSessionFiles()` names, appended to the plugin's own state. Older iPlug2 sessions
still load. When a state is loaded, module and page forget all files that it doesn't carry; a refused state changes none. `PromptForDirectory()` is there, **untested**. Saving isn't supported.

## What to look at

- `ShowMessageBox()` returns at once with `kNoResult`: use the completion handler.
- `OnReset()` runs in `activate` and for the host's `reset`, the latter on the audio thread. If it allocates, locks or takes long, override
  `OnHostReset()` and only clear the sound there.
- The clipboard: text gets in with Cmd/Ctrl+V only, not from a menu.
- System fonts by name don't exist in a page. Skia, Metal, `IWebViewControl`, `PLUG_HOST_RESIZE`, MIDI, sysex and side chains: **untested**.
