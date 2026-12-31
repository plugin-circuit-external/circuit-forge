# Porting a plugin made with Steinberg's SDK

Plugins on the VST 3 SDK build as WCLAPs with their own VSTGUI editor: component and controller are wrapped as a CLAP, and VSTGUI draws on a
canvas in the page. Read [PORTING.md](../PORTING.md) first, this is only what is special about these.

Tried with FogPad 1.0.3, its siblings Homecorrupter, Transformant and Rechoir, one Uhhyou plugin (BasicLimiter: drawn by its own code, a font
in its resources) and the SDK's examples `again`, `againsimple` and `note_expression_synth`. What nobody tried is marked **untested**.

## Licence

- `scripts/fetch-vst3.sh` gets SDK 3.8.0 with VSTGUI 4.15, and `build-port.sh` calls it. Every port uses this one, whatever version the
  plugin names: 3.8.0 is the first under MIT, older ones are under the GPL or a signed agreement. **Never compile a plugin's own older SDK.**
- VSTGUI is under BSD-3-Clause. The notices of both and of what is in them get into the bundle by themselves.
- "VST" is a trademark. Don't use the logo, and leave the word out of the port's name, description and pictures. If a plugin's artwork shows the
  logo, that picture has to be replaced. Put "VST is a registered trademark of Steinberg Media Technologies GmbH." into `wclap/NOTES.md`.

## What the kit has

| File | What it does |
| --- | --- |
| `cmake/circuit-forge-vst3.cmake` | `circuit_forge_vst3_module()` and `circuit_forge_vst3_editor()`. None of the SDK's CMake files are used |
| `patches/vst3sdk-3.8.0-wclap.patch` | WebAssembly as a platform (little endian, POSIX), and a way to give VSTGUI a platform from outside |
| `modules/wclap_vst3/plugin.cpp` | the module: each audio effect class of the factory as a CLAP, with a controller of its own for names, texts and state |
| `modules/wclap_vst3/editor.cpp` | the page: the plugin's controller once more, with its view |
| `modules/wclap_vst3/vstgui_web.cpp` | VSTGUI's platform on a 2D canvas: drawing as on macOS, fonts, pictures, timers, mouse, keys, clipboard |
| `modules/wclap_vst3/vstgui_none.cpp` | the same platform with nothing in it, for the module |
| `modules/wclap_vst3/page/` | the page: `index.html` (replaceable) and `webclap-vst3.js` |

## A plain port

```cmake
cmake_minimum_required(VERSION 3.25)
project(my_plugin VERSION 1.2.3 LANGUAGES C CXX ASM) # projectversion.h is made from this
include("${CIRCUIT_FORGE}/cmake/circuit-forge-vst3.cmake")
file(GLOB sources "${ROOT}/src/*.cpp") # with the factory, without entry files for other formats
add_executable(my_plugin ${sources})   # the same sources in both
if(EMSCRIPTEN)
    circuit_forge_vst3_editor(my_plugin BUNDLE "${BUNDLE}" RESOURCES "${ROOT}/resource/plugin.uidesc" "${ROOT}/resource/background.png")
else()
    circuit_forge_vst3_module(my_plugin BUNDLE "${BUNDLE}" ID com.example.my-plugin SIZE 930 530 FEATURES reverb stereo)
endif()
```

`RESOURCES` are the files of the original's `smtg_target_add_plugin_resources()`, also fonts. A plugin of `SingleComponentEffect` adds
`${CIRCUIT_FORGE_VST3}/public.sdk/source/vst/vstsinglecomponenteffect.cpp` to its sources. With several effects in the factory, the ids are
`ID` and the class id.

An effect whose `createView()` gives nothing gets [the kit's own page](page.md): name it in `circuit_forge_vst3_module(… NO_EDITOR "Its Name")`,
as in the factory. The others keep their editor. If none has one, name all and leave `circuit_forge_vst3_editor()` out.

## What goes between the two

- Parameters: CLAP's ids are the plugin's, values are 0..1 as in the SDK, texts come from the controller.
- `IMessage` goes both ways, also with binary data. The module's controller gets those of the component too, so it may print or count twice.
- State: a CLAP state is a `.vstpreset` file with the state of component and controller. The controller's part comes from the page if one is open.
- `restartComponent()` with new latency, values or titles reaches the host.
- Menus and text fields are VSTGUI's own ones, drawn in the canvas.

## What to look at

- **Memory on the audio thread.** Many plugins make buffers in `process()` when the block's size changes. Move that to `setupProcessing()`.
- **Statics.** Often a sample rate or table is one variable for all instances. The module sets such a plugin up before its first state is loaded.
- **Time.** The layer fills in 120 BPM and 4/4 if the host has none, not marked as valid: some plugins divide by them unasked. An integer division by
  zero, harmless on ARM, ends a WCLAP.
- **Older VSTGUI in the plugin.** With 4.15 `CSlider` takes `{{kLeft, kHorizontal}}` instead of `kLeft | kHorizontal`.
- **Intel intrinsics.** Look for `immintrin.h`. An `#if` that takes everything that isn't ARM for Intel needs `__wasm__` beside the ARM names.
- **Colour profiles in PNG files.** WebKit applies them, the other browsers don't, so the picture check can fail. Seen with the SDK's
  `note_expression_synth`. Take the profile (`iCCP`) out of the pictures.
- **A state with nonsense in it.** Most `setState()` take any number from the file.

## Not there

- OpenGL views, VSTGUI's live editor, dragging out of the window, text as a path (`createTextPath`).
- File dialogs (`CNewFileSelector`): a plugin that loads files needs them built first, see how `docs/iplug2.md` does it.
- More than one view of a plugin. Resizable views are **untested** beyond the size they ask for at the start, as is 64 bit
  processing.

## Comparing with the original

SDK and VSTGUI build natively with `mac/` from the same folder. A small program can create the controller, call `createView()`, attach it to a window
that is never shown, call `onSize()` (without an `IPlugFrame` nothing is drawn before) and draw `VSTGUIEditor::getFrame()` into a
`COffscreenContext`. On FogPad fewer than 0.01 % of the pixels were visibly different.
