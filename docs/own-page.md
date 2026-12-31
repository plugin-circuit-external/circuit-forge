# A page of the port's own

The kit's editors (`circuit_forge_*_editor()`, `ProcessorBridge` in JUCE) do all of this. It is for a page that speaks the frames of
`modules/wclap_juce/protocol.h` itself, or that looks at them before the kit's bridge does.

## States and values that pass each other

The host loads a state while the user turns a knob. The module has the user's value, then the page reads the state and shows the
state's value. So the module sends the page's own value back, and has to know until when.

1. Say `hello` with version 2 only if the page does the rest. With version 1 the module sends values back for one second after a
   state: a page that was busy for longer stays wrong.
2. **Answer every `snapshot` and every `state` with a `read` that repeats its number** (the `u16` after type and flags), also one that the
   page drops or leaves out before the bridge sees it. One `read` stands for all states up to its number. Without it the module sends
   back every value from then on, until the next `hello`.
3. Send `read` after the values that were set before the state arrived, before those set after it, and before the page looks at the
   next frame: not with the next picture.
4. A `param` with `flagReturned` is the page's own value, or one from before the last state. Ignore it if the page has set that parameter since its last `read`, also if
   that value hasn't gone out yet. Otherwise take it, even while the user holds the knob. `protocol::SentValues` keeps count.

A module of its own (a plugin with its own CLAP) has the other half: `protocol::ReadReceipts` and `protocol::TellPage`, used as in
`modules/wclap_dpf/plugin.cpp`. If its protocol is another one, it needs the same rule in its own words.

This is for states. **Host automation** and a value of the page that pass each other without any state can still leave the two apart until
the next change: the host's value wins in one place and the page's in the other. The same goes for states the page itself sends
(`setState` in DPF, in JUCE what isn't a parameter).

| Check | What it looks at |
|---|---|
| `node tools/crossing-check.mjs <bundle>` | the module's half in all these orders, with `PAGE=1` as a page of version 1 |
| `node tools/web-check/together.mjs <bundle> <browser> <x> <y>` | what a real page shows when a state and the value of the knob at x, y come back in one go |
| `tools/crossing-model/` | the rule itself in random orders, with the JUCE pages' `editor_bridge.h` |
