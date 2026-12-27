"""What Cargo linked into a port's two halves, for port-metadata.py: every crate with its licence, the fonts and pictures of the
crates that are really inside, and Rust's own library.

The crates are the normal dependencies in Cargo's resolved tree of each half's target, so neither build scripts nor procedural
macros, which only run at build time. Their versions are those of the port's Cargo.lock.
"""
import html
import json
import re
import struct
import subprocess
import tomllib
from pathlib import Path

from nih_crates import WITHOUT_BROWSER

FORGE = Path(__file__).resolve().parent.parent
LICENCE_FILE = re.compile(r"licen[sc]e|^copying|^unlicense|^copyright", re.I)
TEMPLATES = {"MIT": "MIT.txt", "ISC": "ISC.txt", "Apache-2.0": "Apache-2.0.txt", "MPL-2.0": "MPL-2.0.txt", "BSD-3-Clause": "BSD-3-Clause.txt"}
PLACEHOLDER = re.compile(r"Copyright \(c\) <year> <copyright holders>|<copyright notice>|Copyright \(c\) <year> <owner>\.?")
# Beside the name table of the file itself
FONTS = {"tabler-icons": {"name": "Tabler Icons", "license": "MIT", "url": "https://tabler.io/icons", "notice": "licenses/tabler-icons.txt"},
         "Noto Sans": {"license": "OFL-1.1", "url": "https://fonts.google.com/noto/specimen/Noto+Sans", "notice": "licenses/fonts/OFL-1.1.txt"},
         "Roboto": {"license": "Apache-2.0", "url": "https://fonts.google.com/specimen/Roboto", "notice": "licenses/Apache-2.0.txt"}}
REPOSITORIES = {"nih_plug": "https://github.com/robbert-vdh/nih-plug", "nih_plug_vizia": "https://github.com/robbert-vdh/nih-plug",
                "nih_plug_egui": "https://github.com/robbert-vdh/nih-plug"}


def web_url(url):
    return re.sub(r"\.git$", "", url or "") if (url or "").startswith("https://") else ""


def linked_crates(build):
    """Cargo's packages in a half's library, without the port and the kit's own"""
    rust = build / "rust"
    command = json.loads((rust / "cargo.json").read_text())
    data = json.loads(subprocess.run([*command["cargo"], "metadata", "--format-version", "1", "--locked", "--offline", "--filter-platform",
                                      command["target"], "--features", command["features"], "--manifest-path", str(rust / "port/Cargo.toml")], capture_output=True, text=True, check=True).stdout)
    packages = {package["id"]: package for package in data["packages"]}
    nodes = {node["id"]: node for node in data["resolve"]["nodes"]}
    root, found, waiting = data["resolve"]["root"], {}, [data["resolve"]["root"]]
    while waiting:
        name = waiting.pop()
        if name in found or any("proc-macro" in target["kind"] for target in packages[name]["targets"]):
            continue
        found[name] = packages[name]
        waiting += [d["pkg"] for d in nodes[name]["deps"] if any(kind["kind"] is None for kind in d["dep_kinds"])]
    del found[root]
    return [package for package in found.values() if not package["name"].startswith("wclap_")]


def licence_text(package, folder, limit, licence):
    """The licence files in the crate or above it in its repository. One is enough where there is a choice"""
    files, own = [], folder
    while not files and folder != limit.parent:
        files = [file for file in sorted(folder.iterdir()) if file.is_file() and LICENCE_FILE.search(file.name) and file.suffix not in (".rs", ".html")]
        # A repository's licence isn't that of a crate in it which names another one
        if folder != own and "MPL" in licence and not any("Mozilla Public License" in file.read_text(errors="replace") for file in files):
            files = []
        folder = folder.parent
    if " OR " in licence and any("mit" in file.name.lower() for file in files):
        files = [file for file in files if "apache" not in file.name.lower()]
    if files:
        return "\n\n".join(file.read_text(errors="replace").strip() for file in files), ""
    first = next((name for name in TEMPLATES if re.search(rf"(^|[ (]){re.escape(name)}($|[ )])", licence)), None)
    if not first:
        return "", ""
    authors = [re.sub(r"\s*<.*", "", author) for author in package["authors"]]
    who = f"Copyright (c) {', '.join(authors)}" if authors else ""
    text = (FORGE / "licenses" / TEMPLATES[first]).read_text().strip()
    text = PLACEHOLDER.sub(lambda _: who, text, 1) if PLACEHOLDER.search(text) else f"{who}\n\n{text}"
    return text, "the package has no licence file, so this is the text of the licence it names"


def is_patched(repository, folder):
    """Whether one of the patches for a repository, or crate, changes something in this crate of it"""
    below = f"{folder.relative_to(repository)}/" if folder != repository else ""
    name = re.sub(r"-[0-9a-f]{8}$", "", repository.name)
    if name in WITHOUT_BROWSER:
        return True
    for patch in (FORGE / "patches/rust").glob(f"{name}*.patch"):
        if any(file.startswith(below) for file in re.findall(r"^\+\+\+ b/(\S+)", patch.read_text(), re.M)):
            return True
    return False


def font_names(data):
    """Copyright (0) and family (1 or 16) from a font's name table"""
    names = {}
    for i in range(struct.unpack(">H", data[4:6])[0]):
        tag, _, offset, _ = struct.unpack(">4sIII", data[12 + 16 * i:28 + 16 * i])
        if tag != b"name":
            continue
        _, count, strings = struct.unpack(">HHH", data[offset:offset + 6])
        for j in range(count):
            platform, _, _, name, size, at = struct.unpack(">6H", data[offset + 6 + 12 * j:offset + 18 + 12 * j])
            text = data[offset + strings + at:offset + strings + at + size]
            names.setdefault(name, text.decode("utf-16-be" if platform in (0, 3) else "latin-1", "replace"))
    return names


def media(folder, contents):
    """Fonts, pictures and sounds of a crate that are in one of the wasm files"""
    for path in folder.rglob("*"):
        if path.suffix.lower() in (".ttf", ".otf", ".woff", ".woff2", ".png", ".jpg", ".jpeg", ".svg", ".wav", ".flac") and path.is_file():
            data = path.read_bytes()
            sample = data[len(data) // 2:][:256] if len(data) > 512 else data
            if sample and any(sample in content for content in contents):
                yield path


def standard_library(toolchain):
    """The notices that come with Rust, without the systems' own crates and without the longer licence where there is a choice"""
    text = (toolchain / "share/doc/rust/COPYRIGHT-library.html").read_text()
    parts = re.split(r"(?=<h3>📦)", text)
    kept = [parts[0]] + [p for p in parts[1:] if not re.match(r"<h3>📦 (windows|fortanix|hermit|moto|r-efi|vex|cc-|getopts|rand|shlex)", p)]

    def notices(part):
        found = re.findall(r"<details>.*?</details>", part, re.S)
        if len(found) > 1:
            for one in found:
                if re.search(r"<summary><code>[^<]*APACHE", one):
                    part = part.replace(one, "")
        return part
    plain = html.unescape(re.sub(r"<[^>]+>", "", re.sub(r"<(style|head).*?</\1>", "", "".join(map(notices, kept)), flags=re.S)))
    plain = re.sub(r"\n[ \t]*(\n[ \t]*)+", "\n\n", plain).strip()
    return f"{plain}\n\n{(FORGE / 'licenses/MIT.txt').read_text().strip()}"


def components(builds, port, bundle, declared, copyrights, notice):
    """(components, problems). `declared` are the [[component]] entries of wclap/port.toml: one with crates = ["name"] corrects or
    completes what is known about a crate (its `notice` is the text for one without a licence file), one with files = ["name.ttf"]
    says whose font or picture of a crate this is."""
    builds = [build for build in builds if (build / "rust/cargo.json").is_file()]
    if not builds:
        return [], []
    result, problems = {}, []
    locked = {(p["name"], p["version"]): p for p in tomllib.loads((port / "Cargo.lock").read_text())["package"]}
    contents = [path.read_bytes() for path in bundle.rglob("*.wasm")]
    by_crate = {name: entry for entry in declared for name in entry.get("crates", [])}
    by_file = {name: entry for entry in declared for name in entry.get("files", [])}
    fonts = {}
    for build in builds:
        crates = (build / "rust/crates").resolve()
        for package in linked_crates(build):
            folder = Path(package["manifest_path"]).resolve().parent
            for path in media(folder, contents):
                if path.name in by_file:
                    by_file[path.name]["used"] = True
                elif path.suffix.lower() in (".ttf", ".otf"):
                    names = font_names(path.read_bytes())
                    family = names.get(16) or names.get(1, "")
                    known = next((key for key in FONTS if family.startswith(key)), None)
                    if known:
                        fonts.setdefault(known, []).append(names.get(0, ""))
                    else:
                        problems.append(f"{path}: whose font, under which licence? ([[component]] with files = [\"{path.name}\"])")
                elif path.suffix.lower() not in (".png", ".jpg", ".jpeg", ".svg"): # a crate's few pictures are its own
                    problems.append(f"{path}: whose is it, under which licence? ([[component]] with files = [\"{path.name}\"])")
            key = (package["name"], package["version"])
            if key in result:
                continue
            origin = by_crate.get(package["name"], {})
            origin["used"] = True
            licence = origin.get("license") or re.sub(r"\s*/\s*", " OR ", package["license"] or "")
            patched = crates in folder.parents
            source = locked.get(key, {}).get("source", "")
            repository = re.search(r"/git/checkouts/[^/]+/[^/]+", str(folder))
            limit = crates / folder.relative_to(crates).parts[0] if patched else Path(str(folder)[:repository.end()]) if repository else folder
            text, note = licence_text(package, folder, limit, licence)
            if origin.get("notice"):
                text, note = "\n\n".join(origin.get("copyright", []) + [notice(port, file) for file in origin["notice"]]), ""
            if not licence or not text:
                problems.append(f"crate {package['name']} {package['version']}: no licence ([[component]] with crates = [\"{package['name']}\"])")
            url = REPOSITORIES.get(package["name"]) or web_url(re.sub(r"^git\+([^?#]+).*", r"\1", source) if source.startswith("git+") else package["repository"])
            changed = "changed with circuit-forge's patches/rust" if patched and is_patched(limit, folder) else ""
            result[key] = {"name": package["name"], "kind": "library", "license": licence, "copyright": origin.get("copyright") or copyrights(text),
                           "url": origin.get("url") or url or f"https://crates.io/crates/{package['name']}",
                           "revision": source.rpartition("#")[2] if source.startswith("git+") else package["version"],
                           "note": ", ".join(filter(None, [changed, note])), "text": text}
    for family, owners in fonts.items():
        known = FONTS[family]
        text = "\n".join([*dict.fromkeys(filter(None, owners)), "", (FORGE / known["notice"]).read_text().strip()]).strip()
        result[family] = {"name": known.get("name", family), "kind": "font", "license": known["license"], "url": known["url"],
                          "copyright": copyrights(text) or list(dict.fromkeys(filter(None, owners))), "text": text}
    toolchain = Path(json.loads((builds[0] / "rust/cargo.json").read_text())["toolchain"])
    result["std"] = {"name": "Rust standard library", "kind": "runtime", "license": "(MIT OR Apache-2.0) AND Unicode-3.0", "url": "https://github.com/rust-lang/rust",
                     "revision": toolchain.name.split("-")[0], "copyright": ["Copyright (c) The Rust Project Developers"], "text": standard_library(toolchain)}
    return list(result.values()), problems
