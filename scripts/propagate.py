#!/usr/bin/env python3
"""propagate.py: retail addresses for globals no matched code names, read off retail's own data (since the snapshot of 24 Dec
2026 the names no longer carry addresses). A global the plan already places, whose initialiser in our object holds a pointer
to another global, has that global's retail address at the same offset in retail's data. Repeated until nothing new comes.
Two sources that disagree about a symbol: it is left out. Adds what it finds to native/extra_globals.json, which
add_globals.py puts into the plan. Run after plan.py / vtables.py and before add_globals.py."""
import sys, os, json, struct, collections, bisect
sys.path.insert(0, '/home/claude/scripts')
from coff import Coff
from xbeimg import XbeImage
N = '/home/claude/native/'
plan = json.load(open(N + 'plan.json'))['plan']; x = XbeImage('/home/claude/xbe/default.xbe')
extra_path = N + 'extra_globals.json'
hand = {k: v for k, v in json.load(open(extra_path)).items()} if os.path.exists(extra_path) and '--fresh' not in sys.argv else {}
defs = {}; refs = []                                   # name -> (object, section, value, size); (object, section, offset, name, addend)
for o in sorted(os.listdir(N + 'obj2')):
    c = Coff(N + 'obj2/' + o); secs = {s.index: s for s in c.sections}; by = {s.index: s for s in c.symbols}
    per = collections.defaultdict(list)
    for s in c.symbols:
        if s.section > 0 and s.section in secs: per[s.section].append(s.value)
    for v in per.values(): v.sort()
    for s in c.symbols:
        if s.storage != 2 or s.section <= 0: continue
        sec = secs[s.section]
        if sec.name.split('$')[0] not in ('.data', '.bss', '.rdata'): continue
        L = per[s.section]; i = bisect.bisect_right(L, s.value); end = L[i] if i < len(L) else max(sec.rawsize, sec.vsize)
        defs[s.name] = (o, s.section, s.value, end - s.value)
    for sec in c.sections:
        if sec.name.split('$')[0] not in ('.data', '.rdata') or sec.data is None: continue
        for off, i, t in (sec.relocs or []):
            y = by.get(i)
            if t == 6 and y is not None and y.storage == 2: refs.append((o, sec.index, off, y.name, struct.unpack_from('<I', sec.data, off)[0]))
at = collections.defaultdict(list)
for r in refs: at[(r[0], r[1])].append(r)
known = {k: v['retail'] for k, v in plan.items()}; known.update({k: v for k, v in hand.items() if '|' not in k})
ok = lambda a: 0x411000 <= a < 0x586000
found = {}; bad = set(); todo = [k for k in known if k in defs]; why = {}
while todo:
    nxt = []
    for k in todo:
        o, sec, val, size = defs[k]; base = known.get(k, found.get(k))
        for _, _, off, name, add in at.get((o, sec), ()):
            if not (val <= off < val + size) or name not in defs or name in known or name.startswith('??'): continue
            w = x.read(base + off - val, 4)
            if w is None or len(w) < 4: continue
            a = (struct.unpack('<I', w)[0] - add) & 0xffffffff
            if not ok(a): continue
            if name in found:
                if found[name] != a: bad.add(name); print('disagree', name, hex(found[name]), hex(a), k)
                continue
            found[name] = a; why[name] = k; nxt.append(name)
    todo = nxt
for b in bad: found.pop(b, None)
hand.update(found); json.dump(hand, open(extra_path, 'w'), indent=1)
print('globals placed through retail\'s data:', len(found), 'left out:', len(bad))
