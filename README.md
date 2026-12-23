# circuit-forge

Builds audio plugins as WCLAPs: one threaded `module.wasm` per plugin, for native hosts and any web page, plus the
editor as a web page next to it.

```
scripts/fetch-toolchains.sh                         # compilers, JUCE, CLAP, pinned, about 3 GB
scripts/build-port.sh ../ripplerx                   # -> build/bundles/ripplerx.wclap
scripts/check-port.sh build/bundles/ripplerx.wclap  # PASS or FAIL, one line per check
```

Needs CMake 3.28, Ninja, Python 3 and Node 20. `check-port.sh` builds against a [wclap-bridge](https://github.com/plugin-circuit/wclap-bridge)
checkout in `../wclap-bridge` (or `WCLAP_BRIDGE`) and uses Playwright's browsers (`npx playwright install` in
`tools/web-check`).

| Folder | Contents |
| --- | --- |
| `cmake/` | toolchain files and the functions a port calls: `circuit_forge_module()`, `circuit_forge_editor()` |
| `modules/wclap_core/` | the thread-attach shim, linked into every module |
| `modules/wclap_juce/` | JUCE `AudioProcessor` to CLAP, and JUCE editors in a web page |
| `patches/` | JUCE 8.0.18 for WebAssembly |
| `test-host/` | a web page that hosts a bundle in one audio worklet |
| `tools/` | what `check-port.sh` runs |

## A port

A fork of the plugin with a `wclap/` folder, whose `CMakeLists.txt` includes `cmake/circuit-forge.cmake` (or
`circuit-forge-juce.cmake`) and is configured twice, for the module and for the editor. Examples: RipplerX (JUCE),
Signalsmith Basics (no JUCE, HTML editor), Six Sines (its own CLAP, so `wclap/module.sh` builds the module).

## Rules

- `process` never waits, locks, allocates or calls the host's main-thread functions. Messages to the page, timers and
  state belong to the main thread.
- On a page that isn't cross-origin isolated, threads can't start and everything shares the audio worklet. A plugin
  has to run without its own threads or say that it can't.
- A port must not need our bridge: it runs in every WCLAP host. The original wclap-bridge doesn't load modules with C++
  exceptions yet, so set `CIRCUIT_FORGE_EXCEPTIONS` to `OFF` for plugins that need none.

## Licences

Parts of `modules/wclap_juce/`, `test-host/` and the JUCE patch come from
[open-webclap](https://github.com/andremichelle/open-webclap) (MIT, `licenses/`). JUCE itself and changes to it are under
JUCE's licence (AGPLv3 or commercial), which covers every port that uses it.
