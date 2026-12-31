# Porting a synthesizer made with Gin

[Gin](https://github.com/FigBug/Gin) is Roland Rabien's library for JUCE: parameters, presets, title bar, knobs and oscilloscope of the SocaLabs
plugins. Read [PORTING.md](../PORTING.md) first, this is only what is special about these.

Tried with SN76489 1.1.10 on Gin `07b871f`. SID and PAPU have older copies of the same files in their `wclap/`. A plugin with a modulation
matrix (Wavetable) needs more of Gin and isn't covered.

## What the kit has

| File | What it does |
| --- | --- |
| `cmake/circuit-forge-gin.cmake` | `circuit_forge_gin_module()` and `circuit_forge_gin_editor()` |
| `modules/wclap_gin/gin/` | what is used of Gin: `gin.h` and `gin.cpp` include the plugin's own checkout, and changed copies where a file has to differ |
| `modules/wclap_gin/module.cpp`, `editor.cpp` | both programs, for any `gin::Processor` |
| `modules/wclap_gin/sync.h` | what they exchange beside parameters: samples for the oscilloscope, the user's presets, the editor's size, on-screen keyboards |

```cmake
set(CIRCUIT_FORGE_GIN "${ROOT}/modules/gin")
set(CIRCUIT_FORGE_GIN_NAME SN76489)
set(CIRCUIT_FORGE_GIN_PROCESSOR SN76489AudioProcessor)
include("${CIRCUIT_FORGE}/cmake/circuit-forge-gin.cmake")
add_executable(plugin ${sources})   # without PluginEditor.cpp in the module
if(EMSCRIPTEN)
    circuit_forge_gin_editor(plugin BUNDLE "${BUNDLE}" PRESETS ${presets})   # and LAYOUTS ui.json for gin::LayoutSupport
else()
    circuit_forge_gin_module(plugin BUNDLE "${BUNDLE}" ID com.socalabs.SN76489 DESCRIPTION "..." FEATURE chiptune SIZE 344 188)
endif()
target_include_directories(plugin PRIVATE "${SRC}")
```

`SIZE` is the editor's: 56 x 70 for each place of the grid, and 8 x 48 around it. The module is built with `GIN_HEADLESS=1`.

## In the plugin's sources

- `PluginEditor.h` only `#if ! GIN_HEADLESS`, and `createEditor()` returns nullptr otherwise. No `BinaryData.h`: the logo isn't shipped.
- No crash reporter. `.withoutUpdateChecker().withoutNewsChecker()` in place of `.withMidiLearn()`, and no `midiLearn->processBlock()`.
- The outputs as buses, with `isBusesLayoutSupported()`: the originals leave them to `JucePlugin_PreferredChannelConfigurations`.
- Held keys and register caches are a `juce::Array` and a `std::map`, which allocate while playing.
- Parameter ids that are `const char*` make a new `juce::String` with every lookup in `processBlock()`: declare them as `static const juce::String`.
- Most have no `reset()`, and `prepareToPlay()` keeps held keys and forgets that the chip has lost its registers. CC 120 isn't handled.
- An oscilloscope is filled from a `gin::AudioFifo` of one channel, which has to be public and called `fifo`.
- On-screen keyboards: give the processor `getKeyboards()` and `playKey()`, see `sync.h`. Keys clicked in the page then play, and those the
  host plays are shown. A queue for them must not lose the end of a note when it is full, as it is while no audio runs:
  `modules/wclap_juce/page_notes.h` keeps a place for each.

## Changes in the copies of Gin

- No MIDI learn, no checks for updates and news, no folder watchers.
- Choices in the preset list are no longer ignored for two seconds after a state was loaded. A preset or state sets each parameter once,
  not first to its default, and values that are no numbers are refused.
- Preset names are compared without regard to case, "Default" can't be replaced, and names may begin with `~`.
- The icons are drawn anew, as the origin of Gin's isn't stated. Dialogs dim the picture behind them and no longer make the window narrower.

`wclap/port.toml` has to name the fonts in `gin_resources.cpp` (Barlow and Inter, OFL-1.1), with `LAYOUTS` muParser (MIT), and with an
oscilloscope `gin_triggeredscope.*` ("Copyright 2004-13 by dRowAudio", MIT).
