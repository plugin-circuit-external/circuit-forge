# Comparing the sound with the original

Needed after any change to an engine, its parameters or how it loads presets. One native console program for each of the two
source trees, same compiler and flags, every preset rendered by both, and the results compared bit for bit.

- **Original**: an unchanged checkout of the commit the port is based on. **Ours**: the port's engine sources with its headless
  define. Both with the same JUCE, `-O2 -ffp-contract=off`, and `-DCMAKE_OSX_ARCHITECTURES=x86_64` if the original was made
  for Intel. Build them outside of the repositories.
- **Program**: for each preset make a new processor, `prepareToPlay (48000, 256)`, load the preset, then 2 s of a chord and 1 s
  after its release. For effects a fixed noise and sine instead of notes. Print the preset's name, a hash of the samples' bits
  and the level, then `cmp` both lists. A list of only silent presets proves nothing.
- **Chance**: engines seed themselves from the time, `std::random_device` or JUCE. Replace them for both builds, not in the
  sources: `extern "C" int rand()` and `srand()` in the program, a forced header with `#define random_device`, and
  `juce::Random::getSystemRandom().setSeed (1)` before each preset. Render the original twice: it has to equal itself.
- **Parameters**: print id, name, label, range, interval, skew, default and steps of each, from both, and `cmp`.
- **What the original's editor does to the engine** when a preset loads has to be done by the program for the original.

## The finished module

The comparison above shows that our sources are right. To show that `module.wasm` is, run it in the test page's host in Node 22 (as
`tools/buses-check.mjs` does) and compare its output with the native original's. A few differences are none of the port's:

- the maths library (musl in the module), an FFT from the system (Apple's vDSP, JUCE's own in the module), and denormals, which JUCE's
  native builds set to zero and WebAssembly keeps. With musl's functions, JUCE's FFT and denormals kept in the native build, QDelay's
  390 renders are identical to the bit
- without that effort: differences of about -100 dB or less are rounding. Look for the cause of anything louder: a pitch detector may turn
  rounding into another splice point, but it can also be a conversion or a value nobody initialised
