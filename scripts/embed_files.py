#!/usr/bin/env python3
"""embed_files.py <out.s> <root> <base> <list>: the files named in <list> as data of a module, <out.s>.cpp registers them
with wclap_memfs at <root>/<path relative to base>. The assembler reads the files itself (.incbin), so large ones cost
no compile time."""
import os
import re
import sys

out, root, base, listing = sys.argv[1:]
files = sorted(line for line in open(listing).read().splitlines() if line)
prefix = "wclap_memfs_" + re.sub(r"\W", "_", os.path.basename(out))
asm, table = [], []
for i, path in enumerate(files):
    size, name = os.path.getsize(path), f"{prefix}_{i}"
    asm.append(f'\t.section .rodata.{name},"",@\n\t.globl {name}\n\t.type {name},@object\n\t.p2align 4\n{name}:\n'
               + (f'\t.incbin "{path}"\n' if size else "\t.skip 1\n") + f"\t.size {name}, {max(size, 1)}\n")
    table.append((name, f"{root}/{os.path.relpath(path, base)}", size))
with open(out, "w") as f:
    f.write("".join(asm))
with open(out + ".cpp", "w") as f:
    f.write("// made by scripts/embed_files.py\n#include \"memfs.h\"\n")
    f.writelines(f'extern "C" const unsigned char {name}[];\n' for name, _, _ in table)
    f.write("namespace { const struct Files { Files() {\n")
    f.writelines(f'    wclap_memfs::add ("{path}", {name}, {size});\n' for name, path, size in table)
    f.write("} } files; }\n")
