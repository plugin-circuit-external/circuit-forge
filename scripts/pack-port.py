#!/usr/bin/env python3
"""pack-port.py <bundle.wclap> <out folder>: what a release has

<name>-<version>.tar.gz, the same bytes for the same bundle, and <name>-<version>.json: the bundle's metadata.json with
the archive's size and SHA-256.
"""
import gzip
import hashlib
import json
import sys
import tarfile
from pathlib import Path

bundle, out = Path(sys.argv[1]).resolve(), Path(sys.argv[2])
if not (bundle / "metadata.json").is_file():
    sys.exit(f"pack-port: {bundle.name} has no metadata.json, run port-metadata.sh first")
metadata = json.loads((bundle / "metadata.json").read_text())
missing = [name for name in metadata["licenseFiles"] if not (bundle / name).is_file()]
if missing:
    sys.exit(f"pack-port: {bundle.name} lacks {', '.join(missing)}")


def plain(entry):
    entry.uid = entry.gid = entry.mtime = 0
    entry.uname = entry.gname = ""
    entry.mode = 0o755 if entry.isdir() else 0o644
    return entry


out.mkdir(parents=True, exist_ok=True)
# A port's version ends in .webclap already
kind = "" if ".webclap" in metadata["version"] else ".wclap"
archive = out / f"{metadata['name']}-{metadata['version']}{kind}.tar.gz"
with archive.open("wb") as raw, gzip.GzipFile("", "wb", 9, raw, mtime=0) as packed, tarfile.open(fileobj=packed, mode="w") as tar:
    for path in [bundle, *sorted(bundle.rglob("*"))]:
        if path.name != ".DS_Store":
            tar.add(path, path.relative_to(bundle.parent), recursive=False, filter=plain)
metadata["package"] = {"file": archive.name, "size": archive.stat().st_size, "sha256": hashlib.sha256(archive.read_bytes()).hexdigest()}
(out / f"{metadata['name']}-{metadata['version']}.json").write_text(json.dumps(metadata, indent=2, ensure_ascii=False) + "\n")
print(f"ok   {archive.name} {archive.stat().st_size / 1e6:.1f} MB")
