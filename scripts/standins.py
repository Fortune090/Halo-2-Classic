#!/usr/bin/env python3
"""After a new decompilation snapshot: which Xbox calls did the game's objects start (or stop) using, and which of
the new ones does the layer answer only with a do-nothing stand-in?

  standins.py <previous unresolved3.json> [<current unresolved3.json>] [<the build's defined.txt>]

unresolved3.json (undef3.py) lists every symbol the compiled game objects need from outside; defined.txt (build3.sh)
lists what the layer defines. A newly named console call the layer does not define links against a generated stand-in
that only returns (mkstubs3.py) - the game then runs on without what the call was for. (28 Nov 2026: 0x15b70 became
matched and started calling XGSetPaletteHeader, 0x12560 D3DDevice_SetShaderConstantMode; both were stand-ins and every
P8 bump map unpacked black.) The log's first line counts the stand-ins: it must not grow without a look at each."""
import json, os, sys
prev = json.load(open(sys.argv[1]))
cur = json.load(open(sys.argv[2] if len(sys.argv) > 2 else '/home/claude/native/unresolved3.json'))
dpath = sys.argv[3] if len(sys.argv) > 3 else '/home/claude/native/layer3/build/defined.txt'
have = set(open(dpath).read().split()) if os.path.exists(dpath) else None
prev, cur = set(prev), set(cur)
game = lambda s: s.startswith('?function_') or s.startswith('?g_') or s.startswith('_g_')
new = sorted(s for s in cur - prev if not game(s)); gone = sorted(s for s in prev - cur if not game(s))
print('needed from outside: %d (was %d); new %d, no longer %d' % (len(cur), len(prev), len(new), len(gone)))
bad = 0
for s in new:
    how = '?' if have is None else ('the layer defines it' if s in have else 'STAND-IN: write it in the layer or check that doing nothing is right')
    bad += how.startswith('STAND-IN')
    print('  new   %-60s %s' % (s, how))
for s in gone: print('  gone  %s' % s)
sys.exit(1 if bad else 0)
