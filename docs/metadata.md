# Metadata and licence notices

Every bundle carries `metadata.json` and `THIRD-PARTY.txt`, and a release has the same JSON beside the archive, with the
archive's size and SHA-256. The JSON follows [`schema/webclap-metadata.schema.json`](../schema/webclap-metadata.schema.json):

| Field | What it says |
| --- | --- |
| `name`, `title`, `version`, `description`, `authors`, `homepage` | The bundle. A port has the authors of the original |
| `plugins` | Id, name, vendor, version and features, read from the module itself |
| `license` | Licence of the plugin's own code, as an SPDX expression |
| `bundleLicense` | All licences that apply to the bundle together |
| `thirdParty` | Every library, font, sample and runtime inside: name, licence, copyright, address, commit |
| `source`, `upstream` | The exact commits of the port, the kit and the original, and what was changed |
| `package` | File name, size and SHA-256 of the archive, only in the JSON of a release |

```sh
scripts/build-port.sh ../my-plugin my-plugin
scripts/port-metadata.sh ../my-plugin my-plugin
scripts/pack-port.py build/bundles/my-plugin.wclap build/release
```

## wclap/port.toml

Nobody has to list the libraries. `port-metadata.py` takes every file the build read or copied into the bundle and looks for
the nearest licence file. You write down the plugin itself, and what has no licence file:

```toml
title = "My Plugin"
description = "One sentence"
authors = ["Who made the original"]
license = "GPL-3.0-or-later"
own = ["resources/samples"]    # fonts and samples that belong to the plugin itself

[upstream]
repository = "https://github.com/someone/my-plugin"
commit = "0123456789abcdef0123456789abcdef01234567"    # what the branch wclap is based on
changes = "Built for WebAssembly, with the editor as a separate web module."

[[component]]
name = "Lua"
license = "MIT"
url = "https://www.lua.org"
paths = ["libs/lua"]
notice = ["libs/lua/src/lua.h:420-441"]    # a file, lines of it, or kit:licenses/fonts/OFL-1.1.txt
```

`copied = true` in `[upstream]` is for a port that is not a fork, because only a part of the original's repository was copied into a new one.
The commit then doesn't have to be in the history. Such a port also needs a `version`.

`version = "1.0.0"` before the first `[…]` is for a port of a commit that is newer than the original's last tag and declares a version
of its own. Otherwise the tag counts.

`display_only = true` is for a plugin whose editor has no controls at all, such as a spectrogram, natively too. The check then doesn't
look for something to drag. Instead no drag may change a parameter, and the editor has to show a sound it gets.

`picture_only = true` is for a plugin without any parameter whose editor is nothing but a picture, natively too. The check then only wants to
see it drawn, and dragging must not change the saved state.

`state_only = true` is for a plugin whose editor has controls but none of a parameter, natively too, such as a step sequencer that keeps its
pattern in the state. The drags then have to change the saved state, and loading the state has to bring the same bytes back.

`check_state = "wclap/check-state.bin"` is for a plugin that is silent until the user loads something, such as a sampler without a
sample: a state of the plugin that makes it sound. The check loads it before it listens. Without it the plugin has to be silent.
With `random_start = true` it is for a plugin that starts with other, random values each time: the pictures of the browsers can only be compared
with the same state.

`check_note = 36` is the key the check plays, for a plugin that does nothing at 60. `check_keys = "n"` is for an editor that is worked with the
keyboard only, natively too: the check types this after a click into the middle instead of dragging, and it has to change something.
`check_click = [20, 20]` is for an editor whose controls are in a panel that is closed at first: the check clicks this point, in the editor's
pixels at density 1, before it drags. The click itself must not change a parameter.

A port with several bundles has a `[bundle.<name>]` for each, with what differs there: usually `title` and `description`.

`notice` of a source file without lines takes its first comment. Without `notice`, the entry only corrects the name, licence
or address of something that has a licence file.

It stops with an error if a library has no known licence, if a font or sample isn't mentioned, if a file among the
plugin's own names another licence in its header, if an entry isn't in the build
any more, or if a file comes from outside the checkouts. **Don't silence it by guessing.** Look the thing up; if nobody
knows where it is from, it can't be in the bundle. OB-Xf had a font of 1994 without author or licence, so our build uses
another one in its place.

What it can't see: artwork and presets in the plugin's own folders count as the plugin's. Look for notes about them in the
original's README and docs.

## Rust

`scripts/rust_metadata.py` adds what Cargo linked: the normal dependencies in the resolved tree of each half's target, without build scripts
and procedural macros. Name, licence and address come from the crate's manifest, the text from the licence files in the crate or its
repository. A crate without one gets the text of the licence its manifest names, with its authors, and a `note` that says so. Fonts of a crate are
only listed if their bytes are in a wasm file; the kit knows Noto Sans, Roboto and Tabler Icons. Rust's own library brings its notices along.

It stops at a crate without a licence, a font it doesn't know and a sample. Then `port.toml` needs a `[[component]]` with
`crates = ["name"]`, to give or correct a crate's licence (its `notice` replaces the text), or `files = ["name.ttf"]`, for a crate's file, with `notice`.
Such pictures as a crate has count as the crate's own.

## Your own plugin

Leave out `[upstream]` and add `version`. If its source isn't public, add `source = false` and use a licence such as
`LicenseRef-Proprietary`; the notices of the libraries inside are still written, which most of their licences ask for.
