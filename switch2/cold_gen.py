#!/usr/bin/env python3
"""cold_gen.py <gen dir> <hot order file> <out dir>

Copies the generated game code to <out dir> and marks as `cold` every function that never ran in the console
profile (it is not in the linker order file). GCC then builds those for size, away from the hot code. The Switch 2
toolchain has no PGO profile, so without this every function is built at -O2 and the program takes twice the RAM.
"""
import pathlib, re, shutil, subprocess, sys

src, order, out = map(pathlib.Path, sys.argv[1:4])
hot = set(re.findall(r"\.text\.(?:hot\.)?([A-Za-z_]\w*)", order.read_text()))
if out.exists():
    shutil.rmtree(out)
subprocess.run(["cp", "-a", "--reflink=auto", str(src), str(out)], check=True)
exp = out / "export"
defs = {}
for f in sorted(exp.glob("*.cpp")):
    for m in re.finditer(r'^(extern "C" uint64_t|void) (func_[0-9A-F]{8}(?:_g6)?)\(', f.read_text(), re.M):
        defs[m[2]] = m[1]
def is_hot(n):
    base = n.removesuffix("_g6")
    return n in hot or base in hot or base + "_g6" in hot
cold = [n for n in defs if not is_hot(n)]
lines = ["", "// cold_gen.py: functions that never ran in the console profile"]
for n in cold:
    if n.endswith("_g6"):
        lines.append(f'extern "C" __attribute__((cold)) uint64_t {n}(nwii::runtime::CPUContext& ctx, uint64_t, uint64_t);')
    else:
        lines.append(f"__attribute__((cold)) void {n}(nwii::runtime::CPUContext& ctx);")
(exp / "cold_decls.h").write_text("#pragma once\n" + "\n".join(lines) + "\n")
h = exp / "functions.h"
h.write_text(h.read_text() + '\n#include "cold_decls.h"\n')
print(f"{len(defs)} functions, {len(defs) - len(cold)} hot, {len(cold)} cold")
