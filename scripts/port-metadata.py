#!/usr/bin/env python3
"""port-metadata.py <port checkout> <bundle name> <plugins.json> [version]

Writes THIRD-PARTY.txt and metadata.json (schema/webclap-metadata.schema.json) into build/bundles/<name>.wclap.

What is inside comes from the build's own records: every file Ninja compiled or read, or that was copied into the bundle,
belongs to the nearest folder with a licence file. wclap/port.toml names the plugin and whatever has no licence file. A
library without a known licence, a font or sample that port.toml doesn't mention, or a file from outside the checkouts is an
error.
"""
import functools
import json
import os
import re
import shlex
import shutil
import subprocess
import sys
import tomllib
from pathlib import Path

import rust_metadata

FORGE = Path(__file__).resolve().parent.parent
TOOLS = Path(os.path.realpath(FORGE / ".toolchains"))
VST3 = Path(os.path.realpath(FORGE / ".vst3sdk"))  # fetch-vst3.sh
SCHEMA = FORGE / "schema/webclap-metadata.schema.json"
LICENCE_FILE = re.compile(r"licen[sc]e|^copying|^unlicense|^copyright|^OFL", re.I)
NOT_LICENCE = (".h", ".hpp", ".c", ".cpp", ".py", ".cmake", ".svg", ".js")
VENDORED = {"libs", "lib", "third_party", "thirdparty", "3rdparty", "dep", "deps", "external", "extern", "vendor"}

MEDIA = {".ttf": "font", ".otf": "font", ".woff": "font", ".woff2": "font", ".wav": "samples", ".flac": "samples", ".aif": "samples", ".aiff": "samples",
         ".ogg": "samples", ".mp3": "samples", ".sf2": "samples", ".sfz": "samples"}

# First match counts
SPDX = [
    ("AGPL-3.0-only", r"GNU AFFERO GENERAL PUBLIC LICENSE\s+Version 3"), ("LGPL-3.0-only", r"GNU LESSER GENERAL PUBLIC LICENSE\s+Version 3"),
    ("LGPL-2.1-only", r"GNU LESSER GENERAL PUBLIC LICENSE\s+Version 2\.1"), ("GPL-3.0-only", r"GNU GENERAL PUBLIC LICENSE\s+Version 3"),
    ("GPL-2.0-only", r"GNU GENERAL PUBLIC LICENSE\s+Version 2"), ("Apache-2.0", r"Apache License\s+Version 2\.0"),
    ("OFL-1.1", r"SIL OPEN FONT LICENSE Version 1\.1"), ("BSL-1.0", r"Boost Software License - Version 1\.0"),
    ("Unlicense", r"This is free and unencumbered software released into the public domain"), ("CC0-1.0", r"CC0 1\.0 Universal"),
    ("libpng-2.0", r"PNG Reference Library License version 2"),
    ("HPND", r"Permission is hereby granted, without written agreement and without\s+license or royalty fees"),
    ("BSD-3-Clause", r"Redistribution and use in source and binary forms.*(Neither the (author|names?)|names? of .{0,80}may not be used to\s+endorse)"),
    ("BSD-2-Clause", r"Redistribution and use in source and binary forms"),
    ("Zlib", r"This software is provided ['‘`\"]*as-is['’`\"]*, without any express or implied\s+warranty"),
    ("ISC", r"Permission to use, copy, modify, and(/or)? distribute this software for any\s+purpose with or without fee"),
    ("MIT", r"Permission is hereby granted, free of charge, to any person obtaining"),
]


# How headers name a licence without its text
HEADERS = [("BSL-1.0", r"Boost Software Licen[sc]e"), ("Apache-2.0", r"Apache Licen[sc]e"), ("MIT", r"(under|the) (the )?(terms of the )?MIT Licen[sc]e"),
           ("BSD-3-Clause", r"BSD.{0,12}licen[sc]e"), ("MPL-2.0", r"Mozilla Public License"),
           ("LGPL", r"Lesser General Public Licen[sc]e"), ("AGPL", r"Affero General Public Licen[sc]e"), ("GPL", r"General Public Licen[sc]e")]


def fail(*lines):
    for line in lines:
        print(f"port-metadata: {line}", file=sys.stderr)
    sys.exit(1)


def git(folder, *arguments):
    result = subprocess.run(["git", "-C", str(folder), *arguments], capture_output=True, text=True)
    return result.stdout.strip() if result.returncode == 0 else ""


def web_url(url):
    url = re.sub(r"^git@([^:]+):", r"https://\1/", url)
    return re.sub(r"\.git$", "", url) if url.startswith("https://") else ""


def spdx_of(text):
    return next((name for name, pattern in SPDX if re.search(pattern, text, re.S | re.I)), "")


def header_licence(path):
    """The licence that a source file's own header names, if it does."""
    if path.suffix not in (".h", ".hpp", ".c", ".cc", ".cpp", ".cxx", ".js"):
        return ""
    head = "".join(re.findall(r"/\*.*?\*/|//[^\n]*\n", path.read_text(errors="replace")[:6000], re.S)[:60])
    text = re.sub(r"\n[\s*/#]*", " ", head)
    named = re.search(r"SPDX-License-Identifier:\s*([\w.+-]+)", text)
    if named:
        return named[1]
    return spdx_of(text) or next((name for name, pattern in HEADERS if re.search(pattern, text, re.I)), "")


def or_later(licence, files):
    """GPL-3.0-only as GPL-3.0-or-later if every source file with a notice says so."""
    if not re.fullmatch(r"[AL]?GPL-[\d.]+-only", licence):
        return licence
    texts = [file.read_text(errors="replace")[:4000] for file in files if file.suffix in (".h", ".hpp", ".c", ".cc", ".cpp")]
    notices = [text for text in texts if re.search(r"General Public Licen[cs]e|\bGPL", text)]
    later = notices and all(re.search(r"or\s+(\W+)?later|any\s+(\W+)?later\s+(\W+)?version", text) for text in notices)
    return licence.replace("-only", "-or-later") if later else licence


def copyrights(text):
    lines = [re.sub(r"\s+", " ", line).strip(" */#-") for line in text.splitlines()]
    found = [line for line in lines if re.match(r"(portions )?(copyright|\(c\)|©).*(\d{4}|\(c\)|©)", line, re.I)]
    # Not the licences' own copyright line, nor the sample they give
    return list(dict.fromkeys(line for line in found if "Free Software Foundation" not in line and len(line) < 200
                              and not re.search(r"[<{\[](year|yyyy|owner|name of)", line)))


@functools.cache
def licence_files(folder):
    try:
        names = sorted(entry.name for entry in os.scandir(folder) if entry.is_file())
    except OSError:
        return ()
    return tuple(folder / name for name in names if LICENCE_FILE.search(name) and not name.lower().endswith(NOT_LICENCE))


@functools.cache
def licensed_folder(folder):
    while folder != folder.parent and not licence_files(folder):
        folder = folder.parent
    return folder


def files_of(build):
    """Every file a build folder's Ninja read, except what it generated."""
    names = set()
    for line in subprocess.run(["ninja", "-C", str(build), "-t", "deps"], capture_output=True, text=True).stdout.splitlines():
        if line.startswith("    "):
            names.add(line.strip())
    # Only of what was built: the libraries' own tests and tools may name files of the machine
    targets = subprocess.run(["ninja", "-C", str(build), "-t", "targets", "all"], capture_output=True, text=True).stdout.splitlines()
    known = {line.rsplit(": ", 1)[0] for line in targets}
    # "-t inputs" leaves out what CMake reads as well, such as the source of a configure_file: those are phony targets
    names |= {name for name in (line.removesuffix(": phony") for line in targets if line.endswith(": phony"))
              if os.path.isabs(name) and not name.endswith((".cmake", ".cmake.in", "CMakeLists.txt"))}
    log = [line.split("\t") for line in (build / ".ninja_log").read_text().splitlines()[1:]]
    built = sorted({fields[3] for fields in log if len(fields) > 3 and fields[3] in known and not fields[3].endswith((".o", ".obj")) and (build / fields[3]).exists()})
    for i in range(0, len(built), 200):
        lines = subprocess.run(["ninja", "-C", str(build), "-t", "inputs", *built[i:i + 200]], capture_output=True, text=True).stdout.splitlines()
        names |= {shlex.split(line)[0] if line.startswith("'") else line for line in lines}  # quoted if there is a space in it
    paths = {Path(os.path.realpath(build / name)) for name in names}
    fetched = (build / "_deps", build / "dpf")  # sources in the build folder, dpf is the kit's patched copy
    return {path for path in paths if path.is_file() and (build not in path.parents or any(folder in path.parents for folder in fetched))}


def copied_files(port, bundle):
    """The port's files behind those in the bundle, by name: scripts copy them, so Ninja doesn't know them."""
    names = [path.relative_to(bundle).as_posix() for path in bundle.rglob("*") if path.is_file()]
    for script in bundle.glob("ui/*.js"):  # what Emscripten packed into ui.data
        names += re.findall(r'"?filename"?:\s*"([^"]+)"', script.read_text(errors="replace"))
    index = {}
    for name in git(port, "-c", "core.quotepath=off", "ls-files", "--recurse-submodules").splitlines():
        index.setdefault(name.rsplit("/", 1)[-1], []).append(name.split("/"))

    def common(one, other):
        return next((i for i, (a, b) in enumerate(zip(reversed(one), reversed(other))) if a != b), min(len(one), len(other)))
    found = set()
    for name in names:
        parts = name.strip("/").split("/")
        candidates = index.get(parts[-1], [])
        longest = max((common(parts, candidate) for candidate in candidates), default=0)
        if longest > 1 or Path(name).suffix.lower() in MEDIA:
            found |= {port.joinpath(*candidate) for candidate in candidates if common(parts, candidate) == longest}
    return {path for path in found if path.is_file()}


def notice(port, reference):
    """The text of a file, only its first comment if it is source code. path:first-last takes lines, kit:path is in the kit."""
    base = port
    if reference.startswith("kit:"):
        base, reference = FORGE, reference[4:]
    path, _, lines = reference.partition(":")
    text = (base / path).read_text(errors="replace")
    if lines:
        first, last = map(int, lines.split("-"))
        text = "\n".join(text.splitlines()[first - 1:last])
    elif path.endswith((".h", ".hpp", ".c", ".cc", ".cpp")):
        block = re.match(r"\s*(/\*.*?\*/|(?:[ \t]*(?://[^\n]*)?\n)+)", text, re.S)
        text = block[1] if block else ""
    return text.strip()


RUNTIME = {
    "CMakeRC": {"kind": "library", "license": "MIT", "url": "https://github.com/vector-of-bool/cmrc", "files": [FORGE / "licenses/CMakeRC.txt"]},
    "wasi-libc": {"license": "Apache-2.0 WITH LLVM-exception OR Apache-2.0 OR MIT", "url": "https://github.com/WebAssembly/wasi-libc",
                  "revision": "2e6fb9d8ee0c", "files": [FORGE / "licenses/runtime/wasi-libc.txt"]},
    "musl": {"license": "MIT", "url": "https://musl.libc.org", "files": [FORGE / "licenses/runtime/musl.txt"]},
    "LLVM runtime (libc++, libc++abi, libunwind, compiler-rt)": {
        "license": "Apache-2.0 WITH LLVM-exception", "url": "https://github.com/llvm/llvm-project", "files": [FORGE / "licenses/runtime/llvm.txt"]},
    "Emscripten": {"license": "MIT OR NCSA", "url": "https://github.com/emscripten-core/emscripten", "revision": "7.0.0",
                   "files": [TOOLS / "emsdk-7.0.0/upstream/emscripten/LICENSE"]},
}
# Folders of the toolchain whose licence a file name or a search doesn't give
PAGE_FONT = FORGE / "modules/wclap_page/font"
KNOWN = {
    TOOLS / "juce-8.0.18": {"name": "JUCE", "license": "AGPL-3.0-only", "url": "https://github.com/juce-framework/JUCE", "revision": "8.0.18", "copyright": ["Copyright (c) Raw Material Software Limited"],
                            "note": "also available under a commercial licence, https://juce.com"},
    TOOLS / "juce-8.0.18/modules/juce_graphics/image_formats/jpglib": {"name": "Independent JPEG Group's library", "license": "IJG", "note": "this software is based in part on the work of the Independent JPEG Group",
                                                                       "url": "https://ijg.org"},
    TOOLS / "juce-8.0.18/modules/juce_graphics/image_formats/pnglib": {"name": "libpng", "url": "https://www.libpng.org"},
    TOOLS / "juce-8.0.18/modules/juce_core/zip/zlib": {"name": "zlib", "license": "Zlib", "url": "https://zlib.net"},
    TOOLS / "juce-8.0.18/modules/juce_graphics/fonts/harfbuzz": {"name": "HarfBuzz", "license": "MIT-Modern-Variant", "url": "https://github.com/harfbuzz/harfbuzz"},
    TOOLS / "juce-8.0.18/modules/juce_graphics/unicode/sheenbidi": {"name": "SheenBidi", "url": "https://github.com/Tehreer/SheenBidi"},
    TOOLS / "juce-8.0.18/modules/juce_audio_formats/codecs/flac": {"name": "FLAC", "license": "BSD-3-Clause", "url": "https://github.com/xiph/flac"},
    TOOLS / "juce-8.0.18/modules/juce_audio_formats/codecs/oggvorbis": {"name": "Ogg Vorbis", "license": "BSD-3-Clause", "url": "https://github.com/xiph/vorbis"},
    TOOLS / "clap-1.2.10": {"name": "CLAP", "url": "https://github.com/free-audio/clap", "revision": "1.2.10"},
    TOOLS / "fonts": {"name": "DejaVu Sans", "kind": "font", "license": "Bitstream-Vera AND LicenseRef-Public-Domain", "url": "https://dejavu-fonts.github.io",
                      "revision": "2.37"},
    **{VST3 / folder: {"name": "VST 3 SDK", "url": "https://github.com/steinbergmedia/vst3sdk", "revision": "3.8.0",
                       "note": "VST is a registered trademark of Steinberg Media Technologies GmbH"} for folder in ("base", "pluginterfaces", "public.sdk")},
    VST3 / "vstgui4": {"name": "VSTGUI", "url": "https://github.com/steinbergmedia/vstgui", "revision": "4.15.0"},
    VST3 / "vstgui4/vstgui/thirdparty/expat": {"name": "Expat", "url": "https://github.com/libexpat/libexpat", "revision": "2.1.1", "notice": "kit:licenses/expat.txt"},
    VST3 / "vstgui4/vstgui/thirdparty/miniz": {"name": "miniz", "url": "https://github.com/richgel999/miniz"},
    VST3 / "vstgui4/vstgui/thirdparty/rapidjson": {"name": "RapidJSON", "license": "MIT", "url": "https://github.com/Tencent/rapidjson"},
    VST3 / "vstgui4/vstgui/thirdparty/stb_textedit.h": {"name": "stb_textedit", "license": "MIT OR Unlicense", "url": "https://github.com/nothings/stb",
                                                        "notice": "kit:.vst3sdk/vstgui4/vstgui/thirdparty/stb_textedit.h:1415-1452"},
    PAGE_FONT: {"name": "Barlow Semi Condensed", "kind": "font", "license": "OFL-1.1", "url": "https://github.com/jpt/barlow"},
}


def combined(licences):
    parts = sorted({part.strip("() ") if " OR " not in part else f"({part})" for licence in licences
                    for part in ([licence] if " OR " in licence else licence.split(" AND "))})
    return " AND ".join(parts)


# Libraries whose folder doesn't say enough, by its name
BY_NAME = {"dpf": {"name": "DPF", "url": "https://github.com/DISTRHO/DPF"}, "nanovg": {"url": "https://github.com/memononen/nanovg"},
           "pugl-upstream": {"name": "pugl", "url": "https://github.com/lv2/pugl"},
           "zstd": {"license": "BSD-3-Clause OR GPL-2.0-only", "url": "https://github.com/facebook/zstd"},
           "oui-blendish": {"license": "MIT"}}


def inside(path, folder):
    return folder == path or folder in path.parents


def main():
    if len(sys.argv) < 4:
        fail(__doc__.splitlines()[0])
    port, name = Path(sys.argv[1]).resolve(), sys.argv[2]
    plugins = json.loads(Path(sys.argv[3]).read_text())
    config = tomllib.loads((port / "wclap/port.toml").read_text())
    bundles = config.pop("bundle", {})  # a port with several: [bundle.<name>] has what differs
    if bundles and name not in bundles:
        fail(f"{name}: wclap/port.toml has no [bundle.{name}]")
    config |= bundles.get(name, {})
    bundle = FORGE / f"build/bundles/{name}.wclap"
    builds = [build for half in ("module", "editor") if (build := FORGE / f"build/{name}-{half}").is_dir()]
    # Several bundles, and this one has circuit_forge_page() instead: nothing to build in this half
    builds = [build for build in builds if build.name.endswith("-module") or (build / ".ninja_log").is_file()]

    declared = [{**entry, "folders": [port / path for path in entry.get("paths", [])]} for entry in config.get("component", [])]
    own = [port / path for path in config.get("own", [])]
    folders, runtime, unknown = {}, set(), set()
    paths = sorted(set().union(copied_files(port, bundle), *map(files_of, builds)))
    for path in paths:
        entry = max((e for e in declared if any(inside(path, folder) for folder in e["folders"])),
                    key=lambda e: max(len(folder.parts) for folder in e["folders"] if inside(path, folder)), default=None)
        if entry is not None:
            entry["used"] = True
        elif LICENCE_FILE.search(path.name) or any(inside(path, o) for o in own):
            continue
        elif inside(path, PAGE_FONT):
            folders.setdefault(PAGE_FONT, set()).add(path)
        elif inside(path, VST3):
            folders.setdefault(max((folder for folder in KNOWN if inside(path, folder)), key=lambda folder: len(folder.parts)), set()).add(path)
        elif path.suffix.lower() in MEDIA and not inside(path, TOOLS):
            unknown.add(f"{path if MEDIA[path.suffix.lower()] == 'font' else path.parent}: whose {MEDIA[path.suffix.lower()]}, under which licence?")
        elif inside(path, TOOLS):
            known = max((folder for folder in KNOWN if inside(path, folder)), key=lambda folder: len(folder.parts), default=None)
            if path.relative_to(TOOLS).parts[0].startswith("wasi-sdk"):
                runtime |= {"wasi-libc", "musl", "LLVM runtime (libc++, libc++abi, libunwind, compiler-rt)"}
            elif path.relative_to(TOOLS).parts[0].startswith("emsdk"):
                runtime |= {"Emscripten", "musl", "LLVM runtime (libc++, libc++abi, libunwind, compiler-rt)"}
            elif known:
                folders.setdefault(known, set()).add(path)
            else:
                unknown.add(str(path))
        elif inside(path, port) or any(inside(path, build) for build in builds):
            folder = licensed_folder(path.parent)
            between = path.relative_to(folder).parts[:-1] if inside(path, folder) else path.parts
            # A library's own sources are often in "lib"
            vendored = next((i for i, part in enumerate(between[:-1]) if part in VENDORED and (part != "lib" or folder == port)), None)
            if vendored is not None:
                unknown.add(f"{folder / Path(*between[:vendored + 2])} has no licence file")
            elif not inside(path, folder) or not inside(folder, port) and not any(inside(folder, build) for build in builds):
                unknown.add(f"{path} has no licence file")
            elif folder != port and folder != port / "wclap":
                folders.setdefault(folder, set()).add(path)
            elif (other := header_licence(path)) and other.split("-")[0] != config["license"].split("-")[0]:
                unknown.add(f"{path}: its header says {other}")
        elif inside(path, FORGE):
            folders.setdefault(FORGE, set()).add(path)
        elif path.name not in ("cmake",) and not any(part.lower() == "cmake" or part.startswith("cmake-") for part in path.parts):
            unknown.add(f"{path} is outside the checkouts")

    if any((build / "_cmrc").is_dir() for build in builds): # its generated code embeds the resources
        runtime.add("CMakeRC")

    components = []
    for folder in folders:
        known = KNOWN.get(folder) or BY_NAME.get(folder.name) or {}
        files = [folder / "README"] if known.get("license") == "IJG" else list(licence_files(folder))
        text = notice(port, known["notice"]) if "notice" in known else "\n".join(file.read_text(errors="replace") for file in files)
        licence = known.get("license") or or_later(spdx_of(text), folders[folder])
        if not licence:
            unknown.add(f"{folder}: can't tell the licence of {', '.join(file.name for file in files)}")
        if folder == FORGE:
            known = {"name": "circuit-forge", "url": "https://github.com/plugin-circuit-external/circuit-forge", "revision": git(FORGE, "rev-parse", "HEAD")}
            files += [FORGE / "licenses/open-webclap-MIT.txt"] + ([FORGE / "licenses/DPF-ISC.txt"] if any("wclap_dpf" in str(p) for p in folders[folder]) else [])
            text = "\n".join(file.read_text() for file in files)
        top = Path(git(folder, "rev-parse", "--show-toplevel") or "/")
        own_repository = top == folder and not known
        components.append({
            "name": known.get("name") or re.sub(r"-src$", "", folder.name), "kind": known.get("kind", "library"), "license": licence, "copyright": known.get("copyright") or copyrights(text),
            "url": known.get("url") or (web_url(git(folder, "remote", "get-url", "origin")) if own_repository else ""),
            "revision": known.get("revision") or (git(folder, "rev-parse", "HEAD") if own_repository else ""),
            "note": known.get("note", ""), "text": text if "notice" in known else "\n\n".join(file.read_text(errors="replace").strip() for file in files)})
    # DGL's Resources.cpp is this font as an array: neither its name nor DPF's licence file says so
    for path in {path for paths in folders.values() for path in paths if path.name == "Resources.cpp"}:
        if (file := path.parent / "resources/LICENSE-DejaVuSans.ttf.txt").is_file():
            text = file.read_text(errors="replace").strip()
            components.append({"name": "DejaVu Sans", "kind": "font", "license": "Bitstream-Vera AND LicenseRef-Public-Domain", "copyright": copyrights(text),
                               "url": "https://dejavu-fonts.github.io", "text": text})
    # A few lines inside of other libraries, with a notice of their own that those libraries' licence files leave out
    if any(path.name in ("fontstash.h", "json.hpp", "serializer.hpp", "filesystem.hpp") and "hoehrmann" in path.read_text(errors="replace").lower()
           for path in paths):
        text = (FORGE / "licenses/utf8-decoder.txt").read_text().strip()
        components.append({"name": "Flexible and Economical UTF-8 Decoder", "kind": "library", "license": "MIT", "copyright": copyrights(text),
                           "url": "https://bjoern.hoehrmann.de/utf-8/decoder/dfa/", "text": text})
    for item in sorted(runtime):
        text = "\n\n".join(file.read_text().strip() for file in RUNTIME[item]["files"])
        components.append({"name": item, "kind": "runtime", "copyright": copyrights(text), "text": text,
                           **{key: value for key, value in RUNTIME[item].items() if key != "files"}})
    crates, problems = rust_metadata.components(builds, port, bundle, declared, copyrights, notice)
    unknown.update(problems)
    components += crates
    for entry in declared:
        if (entry.get("crates") or entry.get("files")) and not entry.get("used"):
            unknown.add(f"wclap/port.toml: no crate or file of \"{entry['name']}\" is in the build")
        if entry.get("crates"):
            continue
        if entry["folders"] and not entry.get("used"):
            unknown.add(f"wclap/port.toml: nothing of \"{entry['name']}\" is in the build")
        text = "\n\n".join(entry.get("copyright", []) + [notice(port, file) for file in entry.get("notice", [])])
        if not text and entry["folders"]:  # only corrects what was found
            text = "\n\n".join(file.read_text(errors="replace").strip() for file in licence_files(licensed_folder(entry["folders"][0])))
        if not text:
            unknown.add(f"wclap/port.toml: \"{entry['name']}\" needs a notice")
        components.append({"kind": "library", **{key: entry[key] for key in ("name", "kind", "license", "url", "revision", "note") if key in entry},
                           "copyright": entry.get("copyright") or copyrights(text), "text": text})
    if unknown:
        fail(f"{name}: add these to wclap/port.toml, as [[component]] or, for the plugin's own code, in own:", *sorted(unknown))
    # The same library from two places, such as DPF and the kit's patched copy of it. Of a crate there can be two versions
    components = list({(c["name"], c["text"], c.get("revision") if c in crates else ""): c for c in sorted(components, key=lambda c: bool(c.get("revision")))}.values())
    components.sort(key=lambda component: component["name"].lower())

    upstream = config.get("upstream")  # none: your own plugin, not a port
    if upstream and not upstream.get("copied") and (not git(port, "cat-file", "-t", upstream["commit"]) or subprocess.run(
            ["git", "-C", str(port), "merge-base", "--is-ancestor", upstream["commit"], "HEAD"]).returncode):
        fail(f"{name}: upstream.commit {upstream['commit']} isn't in the port's history")
    version = sys.argv[4] if len(sys.argv) > 4 else config.get("version")
    # A bundle with a version of its own, in a repository whose plugins have different ones. The release keeps its name
    if own_version := bundles.get(name, {}).get("version"):
        version = own_version + (re.search(r"\.webclap.*", version or "") or [".webclap"])[0]
    if not version and upstream:
        version = subprocess.run([str(FORGE / "scripts/port-version.sh"), str(port)], capture_output=True, text=True, check=True).stdout.strip().removeprefix("version=")
    if not version:
        fail(f"{name}: wclap/port.toml needs a version")
    repository = web_url(git(port, "remote", "get-url", "plugincircuit") or git(port, "remote", "get-url", "origin"))
    source = {"repository": repository, "commit": git(port, "rev-parse", "HEAD"),
              "kit": {"repository": "https://github.com/plugin-circuit-external/circuit-forge", "commit": git(FORGE, "rev-parse", "HEAD")}}
    for folder in (port, FORGE):
        if git(folder, "status", "--porcelain", "--untracked-files=no", "--ignore-submodules=dirty"):
            print(f"port-metadata: note: {folder.name} has uncommitted changes, so the commit in metadata.json isn't what was built", file=sys.stderr)

    check_state = FORGE / f"build/metadata/{name}/check-state"  # for check-port.sh
    check_state.unlink(missing_ok=True)
    if "check_state" in config:
        shutil.copyfile(port / config["check_state"], check_state)
    check_random = check_state.with_name("check-random")
    check_random.unlink(missing_ok=True)
    if config.get("random_start"):
        if "check_state" not in config:
            sys.exit("port-metadata: wclap/port.toml: random_start needs a check_state")
        check_random.touch()
    for key in ("check_note", "check_keys", "check_click"):
        file = FORGE / f"build/metadata/{name}/{key.replace('_', '-')}"
        file.unlink(missing_ok=True)
        if key in config:
            file.write_text(",".join(map(str, config[key])) if key == "check_click" else str(config[key]))

    for file in licence_files(port):
        shutil.copyfile(file, bundle / file.name)
    licences = sorted(file.name for file in bundle.iterdir() if file.is_file() and LICENCE_FILE.search(file.name) and file.name != "THIRD-PARTY.txt")
    if not licences:
        fail(f"{name}: the bundle has no licence file of the plugin itself")
    rule = "\n" + "=" * 100 + "\n"
    closed = config.get("source") is False
    if closed and upstream:
        fail(f"{name}: a port has to say where its source is")
    intro = ((f"{config['title']} is a modified version of {upstream['repository']}, commit {upstream['commit']}.\n" if upstream else f"{config['title']}\n")
             + f"By {', '.join(config['authors'])}. Licence: {config['license']}, see {', '.join(licences)}.\n"
             + (f"Changes: {upstream['changes']}\n" if upstream else "") + (config["notice"].strip() + "\n" if "notice" in config else "")
             + ("" if closed else f"Its complete source: {source['repository']}/tree/{source['commit']}\n")
             + f"Built with {source['kit']['repository']}/tree/{source['kit']['commit']}\n\n"
             "It contains the following parts, under these licences:\n\n"
             + "".join(f"- {c['name']} ({c['license']}){' ' + c['url'] if c.get('url') else ''}{', ' + c['note'] if c.get('note') else ''}\n" for c in components))
    (bundle / "THIRD-PARTY.txt").write_text(intro + "".join(
        f"{rule}{c['name']}{rule}\n{c['text']}\n" for c in components))

    metadata = {
        "$schema": json.loads(SCHEMA.read_text())["$id"], "schemaVersion": 1, "name": name, "title": config["title"], "version": version,
        "description": config["description"], **({"homepage": config["homepage"]} if "homepage" in config else {}), "authors": config["authors"],
        "license": config["license"], "bundleLicense": combined([config["license"], *(c["license"] for c in components)]), "licenseFiles": licences + ["THIRD-PARTY.txt"],
        **({"displayOnly": True} if config.get("display_only") else {}),
        **({"pictureOnly": True} if config.get("picture_only") else {}),
        **({"stateOnly": True} if config.get("state_only") else {}),
        **({} if closed else {"source": source}),
        **({} if not upstream else {"upstream": {"repository": upstream["repository"], "commit": upstream["commit"],
                     **({} if not re.search(r"\.webclap", version) else {"version": re.sub(r"\.webclap.*", "", version)}), "changes": upstream["changes"]}}),
        "plugins": plugins,
        "thirdParty": [{key: c[key] for key in ("name", "kind", "license", "copyright", "url", "revision", "note") if c.get(key)} for c in components]}
    try:
        import jsonschema
    except ImportError:
        fail("needs the Python package jsonschema (apt install python3-jsonschema, or uv run --with jsonschema)")
    errors = [f"{'/'.join(map(str, e.path))}: {e.message}" for e in jsonschema.Draft202012Validator(json.loads(SCHEMA.read_text())).iter_errors(metadata)]
    if errors:
        fail("metadata.json doesn't match the schema:", *errors)
    (bundle / "metadata.json").write_text(json.dumps(metadata, indent=2, ensure_ascii=False) + "\n")
    print(f"ok   {name} {version}: {len(components)} third-party parts, {len(plugins)} plugin(s)")


main()
