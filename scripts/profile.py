"""Turn an H2N_PROFILE sample file into a report: the functions and source lines each thread spent its time in.

    python scripts/profile.py <samples.bin> [--pdb h2c-build/out/halo2_native.pdb] [--top 40] [--lines 40]

The samples are (thread, address) pairs of 32-bit words: thread 0 the game's, 1 the render thread. Addresses are
symbolised with llvm-symbolizer in WSL against the build's PDB (the exe is linked at a fixed base, so the addresses
are the same in every run of one build). Inlined functions are listed under the function they were inlined into
and, with --inlined, under their own name as well.
"""
import argparse
import collections
import os
import struct
import subprocess
import sys


def to_wsl(path):
    path = os.path.abspath(path).replace("\\", "/")
    if len(path) > 1 and path[1] == ":":
        return "/mnt/" + path[0].lower() + path[2:]
    return path


def symbolize(pdb, exe, addresses):
    """address -> list of (function, file:line) frames, innermost first"""
    import json
    text = "\n".join("0x%x" % a for a in addresses) + "\n"
    out = subprocess.run(["wsl", "llvm-symbolizer", "--obj=" + to_wsl(exe), "--inlining", "--output-style=JSON"],
                         input=text, capture_output=True, text=True).stdout
    result = {}
    for line in out.splitlines():
        line = line.strip()
        if not line.startswith("{"):
            continue
        j = json.loads(line)
        address = int(j.get("Address", "0"), 16)
        frames = []
        for s in j.get("Symbol", []):
            name = s.get("FunctionName") or "??"
            fn = (s.get("FileName") or "").replace("\\", "/").split("/")[-1]
            frames.append((name, "%s:%s" % (fn, s.get("Line", 0)) if fn else "??"))
        result[address] = frames or [("??", "??")]
    for x in addresses:
        result.setdefault(x, [("??", "??")])
    return result


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("samples")
    root = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
    ap.add_argument("--exe", default=os.path.join(os.path.dirname(root), "h2c-build", "out", "halo2_native.exe"))
    ap.add_argument("--top", type=int, default=30)
    ap.add_argument("--lines", type=int, default=40)
    ap.add_argument("--inlined", action="store_true")
    a = ap.parse_args()

    data = open(a.samples, "rb").read()
    words = struct.unpack("<%dI" % (len(data) // 4), data[: len(data) // 8 * 8])
    by_thread = collections.defaultdict(collections.Counter)
    for i in range(0, len(words), 2):
        by_thread[words[i]][words[i + 1]] += 1
    every = sorted({x for c in by_thread.values() for x in c})
    syms = symbolize(None, a.exe, every)

    names = {0: "the game's thread", 1: "the render thread"}
    for t in sorted(by_thread):
        c = by_thread[t]
        total = sum(c.values())
        funcs = collections.Counter()
        inner = collections.Counter()
        lines = collections.Counter()
        for addr, n in c.items():
            frames = syms[addr]
            funcs[frames[-1][0]] += n              # the outermost: the function the code is in
            inner[frames[0][0]] += n               # the innermost: an inlined function, if any
            lines[(frames[0][0], frames[0][1])] += n
        print("== %s: %d samples" % (names.get(t, "thread %d" % t), total))
        print("  by function (inlined code counted in the function it is inlined into):")
        for f, n in funcs.most_common(a.top):
            print("   %5.1f%%  %s" % (100.0 * n / total, f))
        if a.inlined:
            print("  by innermost function:")
            for f, n in inner.most_common(a.top):
                print("   %5.1f%%  %s" % (100.0 * n / total, f))
        print("  by line:")
        for (f, l), n in lines.most_common(a.lines):
            print("   %5.1f%%  %-28s %s" % (100.0 * n / total, f[:28], l))
        print()


if __name__ == "__main__":
    main()
