# The kit's own interface

For a plugin that has none, or whose only one is JUCE's generic editor. A plugin with a design of its own keeps it.

```cmake
circuit_forge_page(plugin_module BUNDLE "${BUNDLE}")   # beside circuit_forge_module(), for the same target
```

That is all. It works with every framework, with C and without exceptions, because it sits at CLAP: the build renames the plugin's
`clap_entry`, and `modules/wclap_page/page.cpp` puts a layer around each plugin that adds `clap.gui` and `clap.webview`. The page is
`modules/wclap_page/index.html`, copied to `ui/` in the bundle together with its font.

- **JUCE**: give `nullptr` as `editorPage`, and don't call `circuit_forge_editor()`, there is no second build then.
- **DPF**: `DISTRHO_PLUGIN_HAS_UI 0`, as such plugins have it.
- A port with several bundles, some with an editor: leave out `circuit_forge_editor()` for the others.
- One bundle in which only some plugins have an editor: with `NAME no-editor.html` the page gets that name and the layer leaves every plugin
  alone that has `clap.webview` itself. Those without an editor must not offer it. The SDK layer does this by itself (`NO_EDITOR` in
  [vst3.md](vst3.md)).

## What it shows

The plugin's features and parameters decide, there is nothing to set.

| | |
| --- | --- |
| Live view | Audio plugins: spectrum, wave, stereo image and level over 6 s. The input is an area, the output a line in front of it. It starts with the level for dynamics, delay and reverb, with the wave for distortion. Note effects: the notes and controllers of the last 6 s, above what comes in, below what goes out |
| 1 or 2 controls | wide rows |
| 3 to 6 | tall faders |
| 7 to 16 | rows in columns |
| more | rows in groups, named at the left: the parameters' `module` path, or neighbours whose names begin with the same word (`VCF Freq`, `VCF Reso`) or end in the same number (`Freq 1`, `Decay 1`, `Pan 1`) |
| Names instead of numbers | buttons if they fit, else a menu. JUCE doesn't say which parameters are choices, so the layer reads their texts: up to 16 that stay the same over a part of the range each |
| Instruments | a keyboard |

Drag a control, Shift for fine steps, double click for the default, click the number to type one (the plugin reads it with
`text_to_value`), or use the arrow keys. The window can have any size from 360 x 260.

## What it does with the plugin

- Its events go to the plugin and to the host in the next block, or with `flush` while there is none. The audio thread doesn't lock or
  allocate.
- The sound itself isn't touched. Without an open page a block costs one comparison more.
- A plugin without `clap.state` gets one: the values of its parameters. One that has its own keeps it.

## What it can't do

- Settings that aren't parameters.
- Plugins whose extension functions compare the `clap_plugin_t` pointer instead of using its `plugin_data`.
- A module with several plugins works, each gets the page, but the window title is all that tells them apart.
