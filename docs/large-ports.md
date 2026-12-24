# Porting a very large plugin

What the port of Surge XT 1.4.0 (about 190,000 lines, JUCE, 775 parameters) taught, for whoever ports the next plugin of
that size. Read [PORTING.md](../PORTING.md) first. Everything here was seen in that port; what wasn't tried is marked
**untested**. The code is in the port's `wclap/`.

## Size and the first native load

| | Surge XT |
| --- | --- |
| `module.wasm` | 9.5 MB |
| `ui.wasm` | 21 MB |
| Factory files in the bundle | 1989 files, 61 MB |
| Peak memory of the first native load | 0.6 GB (limit: 4 GB) |

The load needed no special work: Surge has no huge start-up function. What keeps the module small is what isn't in it:

- **No editor code.** The processor is compiled with `SURGE_HEADLESS`, which leaves out `createEditor` and everything it
  pulls in. The editor's half compiles the same engine sources without it.
- **No factory files.** Patches, wavetables, impulses and skins are only in the editor's half.
- **Third-party content is an option** (`SURGE_WCLAP_THIRD_PARTY`, off): 430 MB. The build with it on is **untested**.

Take the source lists from the plugin's own `CMakeLists.txt` with a regular expression instead of copying them. A new
release then needs no new list, and a file that is missing shows up as a link error.

## Factory data and files

The module has no file system to rely on, so it never opens a factory file. The editor's half has one, in memory.

1. `factory.py` copies the factory folder into the bundle (`ui/factory/`) and writes `manifest.json`:
   `{"files": [[path, size], ...]}`.
2. `index.html` passes that manifest to `startWebclapUI` as `files`, with a mount point. The worker creates every file
   with its size, and downloads a file when the plugin first reads it. Plugins that only list folders at start download
   nothing.
3. `prefetch` names what the plugin reads while it starts, so that it comes with the editor instead of one by one.
4. The editor loads a patch or wavetable with the plugin's own code and sends the result to the module as state. Samples
   have to be in the state for this: Surge's state contains its wavetables.

`--preload-file` would have made everybody download all 61 MB before the first frame.

Files a user saves live in the editor's memory and are gone when it closes. Keeping them (IndexedDB) is **untested**.

Something that reads *every* file, such as a search index, downloads every file. Surge's patch search is one: it indexes
one patch per frame after the browser first needs it.

## An editor that expects the DSP in its process

Surge's editor reads and writes `SurgeSynthesizer` and `SurgePatch` directly, far beyond parameters. Replacing that
with messages would be a rewrite. So the editor's half has a **complete second engine that never plays**, and the glue keeps
the two patches equal.

| What | Direction | How |
| --- | --- | --- |
| Parameters, macros | both | the kit's bridge |
| Patch, wavetable, oscillator and effect type, everything else | both | the plugin's whole state |
| Modulation routings, parameter options (tempo sync...), LFO steps, MSEG, formula, effect switches | editor to module | own frames |
| On-screen keyboard and wheels | editor to module | `ProcessorBridge::sendMidi` |
| Meters, voice count, tempo, oscilloscope audio, what MIDI controllers moved | module to editor | own frames, 30 per second at most |

**Work `process()` did for the editor** has to happen somewhere else, because the second engine never processes. In Surge
that is loading queued patches, wavetables and effects: `runEngineChores()` in `editor.cpp` does it once per frame. Look
for every queue that `processBlock` empties.

**And the other way round**: queues the DSP fills and the editor empties. Surge reports parameters moved by a MIDI
controller that way; the module now reads that queue and sends it.

**Finding what changed.** Most of these edits aren't reported to the host. After the plugin says that something changed,
`Sync::sendChanges()` compares the patch with what the module has. If only things with their own frame changed, it sends
those. If anything else changed, it sends the whole state. "Anything else" is the state's XML without the parts the
frames cover, plus an identification of the wavetables. An edit the comparison doesn't know costs a state load, but isn't
lost.

**Why not always the whole state.** Loading one restarts what sounds. That is right for a new patch and wrong for a turn
of a modulation depth.

**In the module**, edits with their own frame are prepared on the main thread and swapped in at the start of
`processBlock`, through a queue with one producer and one consumer. The old data goes back through a second queue and is
freed on the main thread. Everything that allocates (patches, wavetables, effect types) loads on the main thread while it
holds the processor's callback lock. The audio thread only tries that lock and plays silence without it.

A state load must be complete when `setStateInformation` returns. Hosts read the state back right away, and the check
compares the two. Surge normally leaves the load to the audio thread.

**Threads.** The editor's half has none. What the plugin does on a worker thread (patch database, wavetable scripts,
filter analysis, oscilloscope) runs inline or as one item per frame, behind `SURGE_NO_THREADS`.

## Lua

LuaJIT compiles to machine code and can't work here. Both halves use plain **Lua 5.2.4** with BitOp, which Surge already
ships for platforms without LuaJIT. Look for such a fallback before writing one.

- Lua's errors are `longjmp`s. wasi-sdk: compile with `-mllvm -wasm-enable-sjlj` and link `setjmp`. Emscripten:
  `-sSUPPORT_LONGJMP=wasm` for compiling and linking.
- WASI lacks `system`, `tmpnam` and `tmpfile`. The module defines them as functions that fail, and `L_tmpnam=32` for
  the compiler. `clock` comes from `wasi-emulated-process-clocks`.
- The speed of formula modulators compared to LuaJIT is **untested**.
- Upstream runs Lua on the audio thread and Lua allocates there. The port didn't change that.

## Problems

| Symptom | Cause | Fix |
| --- | --- | --- |
| `signal.h` errors in JUCE | The plugin needs `LINUX=1` for its paths; JUCE looks at the same name | Set it only on the plugin's own files (`set_source_files_properties`) |
| Missing `std::` functions in the plugin's libraries | Upstream gets the headers through others of its standard library | `-include algorithm -include cstdlib` |
| `_Float16 is not supported` | simde chooses it for WASI | `SIMDE_FLOAT16_API=1` |
| A type from `pffft.h` isn't found | Two libraries have a `pffft.h`, one of them in a namespace | Order of the include folders |
| JUCE functions that don't exist | The plugin uses its own fork of JUCE, the kit the original | `SURGE_STOCK_JUCE` around those calls |
| `juce_osc` doesn't link | The kit has no sockets | `DatagramSocket` that always fails, in `native/files.cpp`; OSC input reports that it couldn't start |
| SQLite doesn't link in the module | No operating system layer for WASI | `SQLITE_OS_OTHER=1` with empty `sqlite3_os_init`/`_end`; the database is the editor's |
| Meters arrive once and then never again. "Audio Output Unavailable" | JUCE converts its clock from `double` to `uint32`. The page's host counts from 1970, so the value saturated at 4294967295 and time stood still: every JUCE timer in the module was dead | The conversion wraps instead (`patches/juce-8.0.18-wclap.patch`) |
| Native check: `silent`, though the same module plays in a browser | The engine starts with its effects queued, and the queue was only emptied by `on_main_thread`, which that host never calls | Empty it in `prepareToPlay`. Never depend on `on_main_thread` to become ready |
| Only WebKit: the editor dies with one function repeated in the stack | Recursion: a list of `shared_ptr`s, one per parameter, freed itself node by node. Chromium and Firefox coped with that depth, WebKit's worker didn't | Free it in a loop (`~ParameterIDCounter`) |
| Menus don't open (a window of 0 x 0 is created) | A bug of the kit, in every JUCE port: JUCE 8.0.18 reads a display's `logicalBounds` and `userBounds`, the kit filled only the deprecated `totalArea` and `userArea` | Fill all of them (`Displays::findDisplays` in `native/windowing.cpp`) |
| A learned controller moves the sound but not the editor | The queue between engine and editor was filled in the module and read in the editor's half | Its own frame (`controlled`) |
| A menu setting changes nothing in the sound | It is a user default that no state contains, so only the editor's engine got it (4 of them in Surge) | `grep` the menu code for every member of the engine it writes, compare with what the state saves, send the rest in a frame (`settings`), also once at the start |
| WebKit's first screenshot is black | Playwright's WebKit lacks what a worker has drawn in the first one, later ones have it | The check looks again. To be sure, read the canvas inside the worker: `page.workers()[0].evaluate(...)` with `canvas.convertToBlob()` |
| A stack trace shows only numbers | Function names are stripped | `--profiling-funcs` on the editor while you look for it, not in the release |
| Notes got lost during a state load | The wrapper skips a block when it doesn't get the lock, and dropped that block's events | It keeps them for the next block (`missedMidi` in `plugin.cpp`) |
| Every edit in the editor came back as a state | The module reported the editor's own edits like changes of its own | `stateChangedByPage` in `plugin.cpp` |

## What the check doesn't see

`check-port.sh` sees a blank editor, an editor that doesn't follow the host's parameters, and one that changes none. It
doesn't notice dead meters, patches that don't load, menus that don't open, or settings that aren't parameters and never
arrive. Drive the editor yourself: a Playwright script that opens the test host, clicks, plays a
note and reads the frame log finds these. Run it in WebKit too.
Compare each result with the plugin's own behaviour before calling it a bug: notes that stop at a patch change, the
125 % zoom on a large screen and a controller that can't be learned (CC 74) were all Surge's own choices.
