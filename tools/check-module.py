#!/usr/bin/env python3
"""check-module.py <bundle.wclap>: module.wasm's imports and exports are what every WCLAP host expects, and no file of the
bundle carries a path of this machine."""
import os
import sys

path = sys.argv[1] + "/module.wasm"
data = open(path, "rb").read()
at = 8


def number():
    global at
    result = shift = 0
    while True:
        byte = data[at]
        at += 1
        result |= (byte & 127) << shift
        shift += 7
        if byte < 128:
            return result


def name():
    global at
    length = number()
    at += length
    return data[at - length:at].decode()


errors, exports, memory = [], set(), None
if data[:8] != b"\0asm\1\0\0\0":
    sys.exit(f"FAIL {path} isn't a WebAssembly module")
while at < len(data):
    section, size = data[at], None
    at += 1
    size = number()
    end = at + size
    if section == 2:
        for _ in range(number()):
            module, field, kind = name(), name(), data[at]
            at += 1
            if kind == 0:
                number()
                if module != "wasi_snapshot_preview1" and (module, field) != ("wasi", "thread-spawn"):
                    errors.append(f"imports {module}.{field}: hosts provide WASI only")
            elif kind == 2:
                flags = data[at]
                at += 1
                number()
                if flags & 1:
                    number()
                memory = flags
            else:
                errors.append(f"imports {module}.{field}: only functions and one memory are allowed")
                break
    elif section == 7:
        for _ in range(number()):
            exports.add(name())
            at += 1
            number()
    at = end

if memory != 3:
    errors.append("doesn't import a shared memory with a maximum: not the threaded build")
for wanted in ("clap_entry", "malloc", "free", "memory", "_initialize", "__indirect_function_table",
               "wclap_thread_abi_version", "wclap_thread_prepare", "wclap_thread_attach", "wclap_thread_join"):
    if wanted not in exports:
        errors.append(f"doesn't export {wanted}")
forge = os.path.dirname(os.path.dirname(os.path.dirname(os.path.abspath(__file__))))
drive = "/".join(forge.split("/")[:3]) if forge.startswith("/Volumes/") else forge # the port may be beside the kit there
private = {folder.encode() for folder in (os.path.expanduser("~"), forge, drive) if folder.count("/") > 1 or folder == "/root"}
for folder, _, names in os.walk(sys.argv[1]):
    for file in names:
        content = open(os.path.join(folder, file), "rb").read()
        for path in private:
            found = content.find(path + b"/")
            if found >= 0:
                text = content[found:found + 160].split(b"\0")[0].decode("latin1")
                errors.append(f"{os.path.relpath(os.path.join(folder, file), sys.argv[1])} contains {text}")
                break
for error in errors:
    print("FAIL", error)
if not errors:
    print(f"ok   {len(data) / 1e6:.1f} MB, threaded, imports and exports are fine")
sys.exit(bool(errors))
