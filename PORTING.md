# Porting a plugin

For whoever ports the next one, person or agent. One port at a time, from start to a passing check.

## Steps

0. **Take the next entry** of [registry.toml](registry.toml) with `status = "candidate"`, set it to `porting`, and at the
   end to `passed` or `blocked` with the reason. Never port a repository that isn't in the list, and never add one: GitHub
   search is full of fake repositories named after commercial plugins.
1. **Look first.** Licence (it must allow a public fork), framework, submodules, and `grep` the sources for threads, locks,
   file access, OpenGL, web views, network and SIMD. Write down what will not work.
2. **Fork folder.** Clone next to `circuit-forge`, branch `wclap` from the latest release tag. Fetch only the submodules
   you need. The plugin's JUCE is not used, ours is.
3. **`wclap/` folder.** Copy it from the closest port: RipplerX (JUCE), OB-Xf (JUCE, files and themes, state beside
   parameters), Helm and Dexed (JUCE, banks of programs, the user's files, `sync.h`), Signalsmith Basics (no JUCE, HTML editor), Six Sines (has its own CLAP build: `module.sh`),
   `examples/dpf-example` (DPF: read [docs/dpf.md](docs/dpf.md)), Polarity SC Dark (NIH-plug with VIZIA: read [docs/nih-plug.md](docs/nih-plug.md)), OctaSine (Rust with its own CLAP and iced: read [docs/rust-clap.md](docs/rust-clap.md)), Neural Amp Modeler (iPlug2: read [docs/iplug2.md](docs/iplug2.md)), FogPad (Steinberg's SDK with VSTGUI: read [docs/vst3.md](docs/vst3.md)). Also read [docs/juce-opengl.md](docs/juce-opengl.md)
   if a JUCE editor uses `OpenGLContext`, and [docs/large-ports.md](docs/large-ports.md) for anything the size of Surge.
4. **Fork, commit, push.** The fork is public, in `plugin-circuit-external`. Commit on `wclap`, one sentence, and push only
   that branch, only to our fork. Make `wclap` its default branch and switch its issues off. CI builds and checks it, see below. The same by hand: `scripts/build-port.sh ../<name>`,
   `scripts/check-port.sh build/bundles/<name>.wclap` (with `WCLAP_BRIDGE` if our bridge isn't beside the kit, also for `port-metadata.sh`). Never open a pull request or an issue at the original: a person does.
5. **No editor, or only JUCE's generic one?** Call `circuit_forge_page()` for the module's target: [docs/page.md](docs/page.md).
   **Look at the editor.** Required before a release: put the screenshots of the check (artifact `checks`, or
   `build/checks/<name>/`) beside a picture of the original, from its website, manual or README, and go through it part by
   part. Every knob, image, text and meter has to be there. The check itself doesn't notice missing knobs. Write down in the
   notes which picture it was. If there is none, build the unchanged original natively and let its editor draw itself with
   `createComponentSnapshot`.
6. **Use it.** Presets, saving and loading, menus, import and export, settings that aren't parameters.
   What works, what doesn't and what was changed goes into `wclap/NOTES.md`.
7. **Compare the sound.** Required before a release if anything in the engine was changed, see "Done means" and
   [docs/compare-sound.md](docs/compare-sound.md).
8. **Release** through CI, then download it, run it once, and set the entry to `passed`.

Changes to the plugin's own sources stay few and small, and general enough to offer upstream. Don't change its sound,
parameters, ids or state format.

## Done means

- `check-port.sh` prints `PASS`, and `check-on-mac.sh` too if CI says "EDITOR NOT CHECKED". Never loosen the check to get there; if the check is wrong, stop and say so.
- After any change to the engine: presets rendered natively by the original's engine and by ours, with the same random seed,
  are identical to the bit. Build both for `x86_64` if the original was made for Intel.
- After any change to parameter code: ids, names, ranges and defaults are the same as in the unchanged plugin.
- The port's notes list what doesn't work.
- The bundle has the licence, the original author's copyright, a line that this is a modified version of which commit, and
  the notices of the libraries, fonts and artwork inside. Artwork, presets and banks without a clear licence are left out or replaced (Dexed's
  cartridges: one with its own initial voice instead). If the
  original forbids its name, the port gets another one.

## CI and releases

The port lives on the branch `wclap` of a public GitHub fork, as few commits on top of the original as possible. Its
`.github/workflows/wclap.yml` calls the kit's workflow, which builds and checks it on Linux after every push:

```yaml
name: WebCLAP
on:
  push:
    branches: [wclap]
  workflow_dispatch:
    inputs:
      release:
        description: Release the bundle if it passes
        type: boolean
        default: false
permissions:
  contents: write
jobs:
  wclap:
    uses: plugin-circuit-external/circuit-forge/.github/workflows/port.yml@main
    with:
      name: my-plugin
      submodules: libs/one libs/two//nested
      release: ${{ inputs.release == true }}
```

- **Look at the original's workflows before the first push.** Delete those on our branch that would run there: they build
  things we don't need, and some send messages to the author's chat.
- **OpenGL editors on a Mac**: WebKit on Linux can't draw JUCE's OpenGL editors, so CI says "EDITOR NOT CHECKED" there. Before the
  release of such a port, run `scripts/check-on-mac.sh plugin-circuit-external/<name> <run>` on a Mac: it checks the bundle of
  that run in WebKit. If no Mac is there, the port waits and the next one goes on.
- **macOS and Windows in CI**: only by hand, after larger changes to the kit:
  `gh workflow run browsers.yml -R plugin-circuit-external/circuit-forge -f repository=plugin-circuit-external/<name>`. GitHub
  often has no Mac free and then drops the job after 20 minutes: `gh run rerun <run> --failed`, or start fewer at once.
- **Version**: the bundle has the original's version, unchanged.
- **Release**: start the workflow by hand with `release`. The tag is the original's last tag, or the version in
  `wclap/CMakeLists.txt` if it has none, plus `.webclap`: `1.3.0.webclap`, then `1.3.0.webclap.2`. Never a leading `v`,
  the originals' release workflows react to it. Every run
  leaves the packed bundle and its JSON as the artifact `release`.
- **Metadata and notices**: the run writes `metadata.json` and `THIRD-PARTY.txt` from the build and `wclap/port.toml`, and
  fails if it finds something without a known licence. See [docs/metadata.md](docs/metadata.md).

## Give up when

The same problem survives three different attempts, the licence is unclear, or the plugin needs something a WCLAP doesn't
have (a network service, a closed library, OpenGL that none of JUCE, DPF and iPlug2 provides). Write down why, leave the branch,
take the next one.

## Known traps

| Symptom | Cause and fix |
| --- | --- |
| The first native load takes minutes and many GB | One huge function. Usually start-up code: a `static const` table in a header, copied into every source file. Make it `inline`, build it in small `noinline` functions. OB-Xf went from 13.6 GB to 0.3 GB |
| The same, and the processor has hundreds of parameters | Its constructor: `ParameterLayout` built from hundreds of arguments, and the clean-up code for as many members. Hand the parameters over as one array and make the constructor `noexcept`; Odin 2 needed both and went from 7.6 GB to 0.2 GB |
| Silent, or empty parameter ids, after making such a table `inline` | It is now built before the `static` strings it uses. Make those `inline` too |
| An editor setting has no effect on the sound | It isn't a parameter and the plugin doesn't report it. Compare it in `wclap_ui_frame` and call `updateHostDisplay` with `withNonParameterStateChanged` (OB-Xf's `editor.cpp`) |
| Parameter changes pile up in the editor | The plugin applies them in `processBlock`, which never runs there. Drain the queue in `wclap_ui_frame` |
| `Operating system currently not supported` (ghc::filesystem) | Use `std::filesystem` through a shim header, with `-fno-char8_t` if the code expects `u8string()` to be a `std::string` |
| SSE code: `xmmintrin.h` is missing or "only meant to be used on x86" | Emscripten's SSE headers work with wasi-sdk too: Curvessor's `CMakeLists.txt` points to them and defines `__SSE__` to `__SSE4_1__`. simde is only needed for AVX or NEON |
| `_Float16 is not supported` (simde) | `SIMDE_FLOAT16_API=1` |
| The original wclap-bridge refuses the module | C++ exceptions. Fine for now; `CIRCUIT_FORGE_EXCEPTIONS OFF` if the plugin needs none |
| Files are missing in the module | `module.wasm` has no file system to rely on. Patches and themes belong to the editor (`--preload-file`) and reach the module as state. If the code reads them by path in many places, `circuit_forge_memfs()` puts them into the module |
| "has a ui/ folder, but the module offers no editor" | The framework switched its GUI off for the module, so it offers no `clap.gui`. The check used to pass this |
| The sound starts only after a while, or never on web hosts | Something waits for `on_main_thread`. A host may call it late: be ready after `activate` |
| The editor crashes when a state is loaded or a preset chosen from outside | It was built anew without `processor->editorBeingDeleted (editor)` before deleting the old one, as every plugin wrapper does |
| After reopening, the editor shows something else than the module plays, and clicks don't help | The editor sets parameters itself while it opens (reloads the chosen preset, say). For 300 ms after a state arrives, `editor_bridge.h` takes such changes for echoes of it and doesn't send them. Keep the editor from doing that (Schrammel OJD's bypass) |
| Rust in the bundle | Its standard library brings crates that `cargo tree` doesn't list: `share/doc/rust/COPYRIGHT-library.html` of the toolchain has their notices |
| Presets, A/B or locks in the open editor are wrong after loading a state | They aren't parameters. Compare them once per frame in `wclap_ui_frame`, and build an editor anew that reads them only when it is made (Room Reverb's `editor.cpp`) |
| "loading the saved state … didn't bring the parameters back" | The state is wrong, or a module without JUCE or DPF doesn't call the host's `params.rescan` after loading |
| `getParameters()` in `editor.cpp` doesn't compile | The plugin hides it with its own. `processor->juce::AudioProcessor::getParameters()` works everywhere |
| `undefined symbol: setjmp` in `module.wasm` | Images or dialogs are linked into it, one `AlertWindow` call is enough. Leave the editor's sources and `juce_gui_*` users out with a define |
| A question in the editor is answered with no at once | Dialogs that block don't exist here. Use the asynchronous ones and go on in their callback (Odin 2's `Helpers::confirm`) |
| Images missing in the editor | They are scaled on threads. Scale each when it is first drawn (Odin 2's `UIAssetManager`) |
| A preset sounds different with the editor closed | The original applies part of it in editor code. Do that in the processor |
| A folder list in the editor stays empty | It is read by a `TimeSliceThread`, and the editor has no threads. If `startThread()` fails, call the clients from a timer (Dexed's `CartManager`) |
| It builds here, but a file is missing in CI | The original's `.gitignore` covers it: `git status --ignored`, then `git add -f` |
| Sidechain or more outputs are missing | Buses the plugin turns on by default are there. For others set `enableAllBuses` in `PluginInfo`, but only if the plugin has a setting for the sidechain: hosts connect silence to one nobody uses |
| The original has a CLAP of its own by clap-juce-extensions | Its CLAP id and features have to match. If its parameters have no id (`addParameter` with a plain `AudioProcessorParameter`), add `JUCE_WEBCLAP_CLAP_JUCE_EXTENSIONS_IDS=1` to `CIRCUIT_FORGE_JUCE_DEFINITIONS` before the first release, never after it: it changes the parameters' CLAP ids |
| The original's factory programs can't be chosen | If they are JUCE's (`getNumPrograms()`), define `JUCE_WEBCLAP_PROGRAMS=1` for `plugin.cpp` before the first release: a parameter "Program" and a menu above the editor, see `wclap_juce/plugin.h` |
| With `JUCE_WEBCLAP_PROGRAMS=1`, a loaded state or automated values are overwritten a moment later | The plugin applies a program after `setCurrentProgram()` has returned. The kit runs JUCE messages (`AsyncUpdater`) before it goes on, but doesn't wait for a timer or a thread of the plugin's own: apply the program in `setCurrentProgram()` itself, it's on the main thread |
| MIDI output | Works for messages of up to 3 bytes, with `JucePlugin_ProducesMidiOutput=1` and `producesMidi()`. A plugin that makes notes and no sound needs `CLAP_PLUGIN_FEATURE_NOTE_EFFECT` first in its features, also where the original calls itself an instrument for some hosts: the checks then ask for notes instead of sound, and `held=` in the native one counts notes that never end. There is no sysex, in or out: say so in the notes, and don't let the plugin build messages nobody gets |
| The user's presets or other files are gone after reopening the editor | The module has to keep them: `wclap_juce/file_sync.h`, one `FileSync` in each half. It takes any name inside the folder; don't write your own with a list of allowed names |
| Importing a preset file | Check that it is one before copying it or changing anything. Make its name legal (`File::createLegalFileName`), its extension lower case, and use that one name for file, menu and state |
| Menus of combo boxes lie over the box, with a scroll arrow | JUCE 8 does that for `withItemThatMustBeVisible`. Override `getOptionsForComboBoxPopupMenu` without it (ZL Inflator) |
| A damaged state silences the plugin, but not the native one | `size_t` has 32 bits: `count * sizeof (float)` wraps and passes the check. Divide the bytes that are there instead (Noise Repellent) |
| Links to web pages | They open in a new tab (`URL::launchInDefaultBrowser`). A native host's webview may ignore that. Files and folders can't be opened |
| Something follows the host's tempo | "Transport plays" on the test page, or `{type: "transport", tempo: 120}` to its host. Try it stopped, playing and without any |
| Settings saved in the editor are lost | The editor's files live in memory until it closes. Say so in the notes; what a session needs belongs in the state |
| `signal.h` errors in JUCE | The plugin needs `LINUX=1` for its own code, and JUCE looks at the same name. Set it only on the plugin's files (`set_source_files_properties`) |
| Something works in the original and not here, and the plugin brings its own JUCE | Compare that JUCE with the original of the same version (`diff -ru`): authors change it, and their functions still compile with ours but nobody calls them |
| Firefox or WebKit has no WebGL on Linux | They need a display, also headless. `check-port.sh` starts Xvfb if there is none |
| "EDITOR NOT CHECKED, this WebKit has no WebGL in workers" | JUCE's OpenGL editors draw in a worker. WebKit on Linux can't do that there, so the check skips the editor in that one browser. `scripts/check-on-mac.sh` checks it on a Mac, where WebKit can |
| An oscillator sounds slightly different from the Intel original | A `double` above 2^32 converted to `unsigned int` wraps on Intel, but WebAssembly and ARM clamp it. Convert to `long long` first. `-fsanitize=undefined` finds these places. Add `-fwrapv` if phases are integers that overflow |
| A notice you changed isn't in the bundle | Files copied after linking are only copied when it links again: touch a source file |

## Limits

Wrap builds in a memory cap and keep at most two ports building at once. The real-time check needs a quiet machine: don't
run it next to a build.
