#!/usr/bin/env python3
"""nih_crates.py <port checkout> <plugin's crate folder> <framework folder, "" or "none"> <cargo> <out>

Prepares the Rust build of a port (cmake/circuit-forge-nih.cmake runs it). The framework is "none" for a plugin without NIH-plug:

  <out>/port/Cargo.toml               the port's wclap/Cargo.toml, with @PORT@ (the checkout) and @CRATES@ filled in. Beside it links
                                      to what the plugin's crate folder has: its code may include files from there
  <out>/port/Cargo.lock               the checkout's, less what isn't needed: the versions are the original's
  <out>/crates/<name>                 the plugin's framework folder (nih_plug, nih_plug_vizia ...; without one, those of NIH-plug's
                                      repository in the version of Cargo.lock), the kit's crates
                                      (modules/wclap_nih/rust) and the crates that need a patch (patches/rust)

A crate of the framework folder is patched with patches/rust/<name>.patch. Any other patch there is for a crate or a git
repository in Cargo.lock: it is downloaded in exactly that version, patched and put in its place with [patch]. If versions differ too
much for one patch there can be several, <name>-<anything>.patch: the first that fits completely is taken. For the crates in
WITHOUT_BROWSER the text of their conditions is changed first.
Files that stay the same aren't touched, so that Cargo only builds what has changed.
"""
import filecmp
import hashlib
import io
import re
import shutil
import subprocess
import sys
import tarfile
import tomllib
import urllib.request
from pathlib import Path

FORGE = Path(__file__).resolve().parent.parent
PATCHES = FORGE / "patches/rust"
EDITORS = ("nih_plug_vizia", "nih_plug_egui")
# What a plugin without NIH-plug can have
WINDOWS = ("iced_baseview", "egui-baseview", "vizia", "baseview")
# These take every WebAssembly for one with wasm-bindgen, whose target_os is "unknown". Emscripten is a Unix
WITHOUT_BROWSER = ("iced_audio", "iced_aw", "iced_core", "iced_futures")
PACKAGES = set()  # names in Cargo.lock


def fail(message):
    sys.exit(f"nih_crates.py: {message}")


def patches_for(name):
    # egui-baseview.patch and egui-baseview-0.7.patch aren't egui's
    others = [other for other in PACKAGES if other.startswith(f"{name}-")]
    variants = [p for p in sorted(PATCHES.glob(f"{name}-*.patch")) if not any(f"{p.stem}-".startswith(f"{o}-") for o in others)]
    return [p for p in [PATCHES / f"{name}.patch", *variants] if p.exists()]


def without_browser(folder):
    for path in [*folder.rglob("*.rs"), folder / "Cargo.toml"]:
        text = path.read_text()
        changed = re.sub(r'target_arch = (\\?)"wasm32', r'target_os = \1"unknown', text)
        if changed != text:
            path.write_text(changed)


def apply_patch(name, folder):
    if name in WITHOUT_BROWSER:
        without_browser(folder)
    candidates = patches_for(name)
    for patch in candidates:
        command = ["patch", "-p1", "--forward", "--batch", "--input", str(patch)]
        if subprocess.run([*command, "--dry-run"], cwd=folder, capture_output=True).returncode == 0:
            subprocess.run(command, cwd=folder, capture_output=True, check=True)
            for leftover in folder.rglob("*.orig"):
                leftover.unlink()
            return
    if candidates:
        fail(f"no patches/rust/{name}*.patch fits this version of {name}, see docs/nih-plug.md")


def download(package, folder):
    """A crate's or a git repository's files, exactly as Cargo.lock names them"""
    source = package["source"]
    if source.startswith("registry+"):
        file = f"{package['name']}-{package['version']}"
        url = f"https://static.crates.io/crates/{package['name']}/{file}.crate"
        with urllib.request.urlopen(url, timeout=60) as response:
            data = response.read()
        if hashlib.sha256(data).hexdigest() != package["checksum"]:
            fail(f"wrong checksum: {url}")
        with tarfile.open(fileobj=io.BytesIO(data)) as archive:
            archive.extractall(folder.parent / "unpacked", filter="data")
        (folder.parent / "unpacked" / file).rename(folder)
        (folder.parent / "unpacked").rmdir()
    else:
        url, commit = re.fullmatch(r"git\+([^?#]+)[^#]*#(\w+)", source).groups()
        folder.mkdir(parents=True)
        for command in (["init", "-q"], ["fetch", "-q", "--depth", "1", url, commit], ["checkout", "-q", "FETCH_HEAD"]):
            subprocess.run(["git", "-c", "core.autocrlf=false", *command], cwd=folder, check=True)
        shutil.rmtree(folder / ".git")


def framework_from_lock(packages, out):
    """nih_plug and the editor's crate beside it, like the folder that other plugins bring, for one that takes both from git"""
    packages = {p["name"]: p for p in packages if p["name"] in ("nih_plug", *EDITORS) and p.get("source", "").startswith("git+")}
    if "nih_plug" not in packages:
        fail("nih_plug doesn't come from git: say FRAMEWORK")
    folder = out / f"framework-{packages['nih_plug']['source'].split('#')[1][:8]}"
    if not folder.exists():
        partial = out / "partial"
        shutil.rmtree(partial, ignore_errors=True)
        partial.mkdir(parents=True)
        download(packages["nih_plug"], partial / "all")
        (partial / "framework/nih_plug").mkdir(parents=True)
        for name in ("Cargo.toml", "LICENSE", "src", "nih_plug_derive"):
            (partial / "all" / name).rename(partial / "framework/nih_plug" / name)
        manifest = partial / "framework/nih_plug/Cargo.toml"
        manifest.write_text(re.sub(r"^\[workspace\]\n.*?^\]\n", "", manifest.read_text(), flags=re.S | re.M))
        for editor in packages.keys() - {"nih_plug"}:
            (partial / "all" / editor).rename(partial / "framework" / editor)
            manifest = partial / "framework" / editor / "Cargo.toml"
            manifest.write_text(manifest.read_text().replace('path = ".."', 'path = "../nih_plug"'))
        (partial / "framework").rename(folder)
        shutil.rmtree(partial)
    return folder


def packages_of_editor(packages):
    """What nih_plug_vizia, nih_plug_egui or the window and widgets of another plugin need, without nih_plug: its standalone feature
    can have another version of the same crate, and [patch] has room for one"""
    def find(dependency):
        name, version, source = (dependency.split() + [None, None])[:3]
        return [p for p in packages if p["name"] == name and version in (None, p["version"])
                and (source is None or p.get("source", "").split("#")[0] == source.strip("()").split("#")[0])]

    found, waiting = [], [package for editor in EDITORS for package in find(editor)] or [p for name in (*WINDOWS, *WITHOUT_BROWSER) for p in find(name)]
    while waiting:
        package = waiting.pop()
        if package not in found and package["name"] != "nih_plug":
            found.append(package)
            for dependency in package.get("dependencies", []):
                waiting += find(dependency)
    return sorted(found, key=lambda p: (p["name"], p["version"]))


def update(new, old):
    """Makes old the same as new, and leaves files alone that are the same already"""
    old.mkdir(parents=True, exist_ok=True)
    names = {p.name for p in new.iterdir()}
    for path in old.iterdir():
        if path.name not in names:
            shutil.rmtree(path) if path.is_dir() and not path.is_symlink() else path.unlink()
    for path in new.iterdir():
        target = old / path.name
        if path.is_dir():
            if target.exists() and not target.is_dir():
                target.unlink()
            update(path, target)
        elif not target.is_file() or not filecmp.cmp(path, target, shallow=False):
            shutil.copyfile(path, target)


def write(path, text):
    path.parent.mkdir(parents=True, exist_ok=True)
    if not path.exists() or path.read_text() != text:
        path.write_text(text)


def main():
    has_framework = sys.argv[3] != "none"
    port, plugin, framework, cargo, out = (Path(argument).resolve() if argument else None for argument in sys.argv[1:6])
    original_lock = (port / "Cargo.lock").read_text()
    packages = tomllib.loads(original_lock)["package"]
    PACKAGES.update(package["name"] for package in packages)
    work, cache = out / "new", out / "download"
    shutil.rmtree(work, ignore_errors=True)
    work.mkdir(parents=True)

    if has_framework:
        framework = framework or framework_from_lock(packages, out)
        folders = [*framework.iterdir(), *(FORGE / "modules/wclap_nih/rust").iterdir()]
    else:
        folders = [FORGE / "modules/wclap_nih/rust/open", FORGE / "modules/wclap_nih/rust/wclap_page"]
    ours = set()
    for folder in folders:
        if not (folder / "Cargo.toml").exists() or folder.name in EDITORS and not (framework / folder.name).exists():
            continue
        # The kit's stand-in for a crate gets another folder: the plugin has the real one, too
        name = f"wclap_{folder.name}" if folder.name in ours else folder.name
        shutil.copytree(folder, work / name, ignore=shutil.ignore_patterns("target", ".git"))
        ours.add(name)
        if folder.parent == framework:
            apply_patch(folder.name, work / name)

    # Everything of a patched repository: its crates depend on each other
    overrides = {}
    names = {re.sub(r"\.patch$", "", p.name) for p in PATCHES.glob("*.patch")} - ours
    for package in packages_of_editor(packages):
        source = package.get("source", "")
        repository = re.search(r"/([^/?#]+?)(\.git)?[?#]", source) if source.startswith("git+") else None
        name = repository.group(1) if repository else package["name"]
        if not source or not (patches_for(name) or name in WITHOUT_BROWSER) or name in ours:
            continue
        folder = f"{name}-{hashlib.sha256((source if repository else package['version']).encode()).hexdigest()[:8]}"
        if not (work / folder).exists():
            if not (cache / folder).exists():
                shutil.rmtree(out / "partial", ignore_errors=True)
                (out / "partial").mkdir()
                download(package, out / "partial" / folder)
                cache.mkdir(exist_ok=True)
                (out / "partial" / folder).rename(cache / folder)
            shutil.copytree(cache / folder, work / folder)
            apply_patch(name, work / folder)
        crates = {tomllib.loads(m.read_text()).get("package", {}).get("name"): m.parent for m in (work / folder).rglob("Cargo.toml")}
        # A framework folder with its own version of one of these crates: it goes where the others look for it. egui-baseview's
        # repository has its own nih_plug_egui, which nobody uses
        own = (ours - {"nih_plug", *EDITORS}) & crates.keys()
        for crate in own:
            if (work / crate).exists():
                shutil.rmtree(crates[crate])
                (work / crate).rename(crates[crate])
        registry = "crates-io" if not repository else re.match(r"git\+([^?#]+)", source).group(1)
        patched = overrides.setdefault(registry, {})
        patched.update({crate: out / "crates" / crates[crate].relative_to(work) for crate in own})
        patched[package["name"]] = out / "crates" / crates[package["name"]].relative_to(work)

    update(work, out / "crates")
    shutil.rmtree(work)

    manifest = (port / "wclap/Cargo.toml").read_text().replace("@PORT@", str(port)).replace("@CRATES@", str(out / "crates"))
    for registry, crates in sorted(overrides.items()):
        section = registry if registry == "crates-io" else f'"{registry}"'
        manifest += f"\n[patch.{section}]\n" + "".join(f'{name} = {{ path = "{path}" }}\n' for name, path in sorted(crates.items()))
    write(out / "port/Cargo.toml", manifest)
    for path in plugin.iterdir():
        link = out / "port" / path.name
        if path.name not in ("Cargo.toml", "Cargo.lock", "target") and not link.exists():
            link.symlink_to(path)

    # Cargo takes out what the port doesn't need and what is patched. It may not choose anything itself
    lock = out / "port/Cargo.lock"
    before = lock.read_text() if lock.exists() else None
    fingerprint = out / "lock-of.sha256"
    # The kit's crates and the patched ones, too: a new dependency of theirs belongs in the lock file
    manifests = [m.read_text() for m in sorted((out / "crates").rglob("Cargo.toml"))]
    now = hashlib.sha256("".join([original_lock, manifest, *manifests]).encode()).hexdigest()
    if before is None or not fingerprint.exists() or fingerprint.read_text() != now:
        lock.write_text(original_lock)
        subprocess.run([str(cargo), "metadata", "--format-version", "1", "--manifest-path", str(out / "port/Cargo.toml")],
                       stdout=subprocess.DEVNULL, check=True)
        allowed = {(p["name"], p["version"], p.get("checksum")) for p in packages}
        result = tomllib.loads(lock.read_text())
        if unused := [package["name"] for package in result.get("patch", {}).get("unused", [])]:
            fail(f"Cargo doesn't use the patched {', '.join(unused)}")
        for package in result["package"]:
            if "source" in package and (package["name"], package["version"], package.get("checksum")) not in allowed:
                fail(f"{package['name']} {package['version']} isn't in the original's Cargo.lock")
        fingerprint.write_text(now)


if __name__ == "__main__":
    main()
