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
   parameters), Signalsmith Basics (no JUCE, HTML editor), Six Sines (has its own CLAP build: `module.sh`),
   `examples/dpf-example` (DPF: read [docs/dpf.md](docs/dpf.md)).
4. **Build and check**: `scripts/build-port.sh ../<name>`, `scripts/check-port.sh build/bundles/<name>.wclap`.
5. **Look at the screenshots** in `build/checks/<name>/`, and try what the check can't know: presets, menus, settings that
   aren't parameters.
6. **Commit** on `wclap`, one sentence. Never push, never open a pull request or an issue: a person does that.

Changes to the plugin's own sources stay few and small, and general enough to offer upstream. Don't change its sound,
parameters, ids or state format.

## Done means

- `check-port.sh` prints `PASS`. Never loosen the check to get there; if the check is wrong, stop and say so.
- After any change to parameter code: ids, names, ranges and defaults are the same as in the unchanged plugin.
- The port's notes list what doesn't work.

## Give up when

The same problem survives three different attempts, the licence is unclear, or the plugin needs something a WCLAP doesn't
have (its own OpenGL context, except in DPF's editors, a network service, a closed library). Write down why, leave the branch, take the next one.

## Known traps

| Symptom | Cause and fix |
| --- | --- |
| The first native load takes minutes and many GB | One huge function. Usually start-up code: a `static const` table in a header, copied into every source file. Make it `inline`, build it in small `noinline` functions. OB-Xf went from 13.6 GB to 0.3 GB |
| Silent, or empty parameter ids, after making such a table `inline` | It is now built before the `static` strings it uses. Make those `inline` too |
| An editor setting has no effect on the sound | It isn't a parameter and the plugin doesn't report it. Compare it in `wclap_ui_frame` and call `updateHostDisplay` with `withNonParameterStateChanged` (OB-Xf's `editor.cpp`) |
| Parameter changes pile up in the editor | The plugin applies them in `processBlock`, which never runs there. Drain the queue in `wclap_ui_frame` |
| `Operating system currently not supported` (ghc::filesystem) | Use `std::filesystem` through a shim header, with `-fno-char8_t` if the code expects `u8string()` to be a `std::string` |
| `_Float16 is not supported` (simde) | `SIMDE_FLOAT16_API=1` |
| The original wclap-bridge refuses the module | C++ exceptions. Fine for now; `CIRCUIT_FORGE_EXCEPTIONS OFF` if the plugin needs none |
| Files are missing in the module | `module.wasm` has no file system to rely on. Patches and themes belong to the editor (`--preload-file`) and reach the module as state. If the code reads them by path in many places, `circuit_forge_memfs()` puts them into the module |
| No screenshots, but `PASS` | The module offers no `clap.gui`, so the check takes it for a plugin without editor |

## Limits

Wrap builds in a memory cap and keep at most two ports building at once. The real-time check needs a quiet machine: don't
run it next to a build.
