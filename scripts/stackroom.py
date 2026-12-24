#!/usr/bin/env python3
"""stackroom.py <exe> <map>: compiled game functions that hand a callee the address of a local which the callee writes
past the end of the caller's frame - onto the caller's return address.

Why. A source of the decompilation is proven by comparing what it compiles to WITH link-time code generation against
retail's code. There a small callee is expanded in place and the frame grows; a local that the source declares too
small can still have room. H2Classic compiles the same sources without link-time code generation (every function a
function): the frame is the size the source says, and a callee that writes more than the local holds writes onto what
lies above it - at the top of the frame, the return address. First case (user's build 64 stop, 25 Nov 2026):
function_cfec0's `real actor_vector[2]` handed to function_1e3370, which writes a vector3f.

What it finds: `lea reg, [esp+K]` (the address of a local) passed in ecx or edx or pushed, to a function called
directly, where that function (or one it passes the pointer on to, three levels deep) stores through the pointer at an
offset that reaches the caller's return address. It does not see: stores through a pointer kept in memory, block copies
(rep movs), calls through pointers, or a write that only runs over other locals.
"""
import sys, re, struct, bisect
import capstone
from capstone import x86_const as X

exe_path, map_path = sys.argv[1], sys.argv[2]
d = open(exe_path, 'rb').read()
pe = struct.unpack_from('<I', d, 0x3c)[0]; nsec, = struct.unpack_from('<H', d, pe + 6); opt, = struct.unpack_from('<H', d, pe + 20)
base, = struct.unpack_from('<I', d, pe + 24 + 28)
secs = []; at = pe + 24 + opt
for i in range(nsec):
    vsize, va, rsize, rptr = struct.unpack_from('<4I', d, at + 8); secs.append((base + va, vsize, rptr, rsize)); at += 40
def code(a, n):
    for va, vsize, rptr, rsize in secs:
        if va <= a < va + min(vsize, rsize): return d[rptr + a - va: rptr + a - va + n]
    return None
syms = []
for line in open(map_path, errors='replace'):
    m = re.match(r'\s*0001:[0-9a-f]{8}\s+(\S+)\s+([0-9a-f]{8,16})\s+(?:f\s+)?(?:i\s+)?(\S+)\s*$', line)
    if m and not m.group(1).startswith('$L'): syms.append((int(m.group(2), 16), m.group(1), m.group(3)))
syms.sort(); starts = [s[0] for s in syms]
game = {a: (n, o) for a, n, o in syms if o.endswith('.obj')}
CHKSTK = {a for a, n, o in syms if n in ('__chkstk', '__alloca_probe', '_chkstk', '_alloca_probe')}
def extent_of(a):
    i = bisect.bisect_right(starts, a)
    return (starts[i] if i < len(starts) else a + 0x400) - a
md = capstone.Cs(capstone.CS_ARCH_X86, capstone.CS_MODE_32); md.detail = True

FULL = {}
for names, full in ((('eax', 'ax', 'al', 'ah'), 'eax'), (('ebx', 'bx', 'bl', 'bh'), 'ebx'), (('ecx', 'cx', 'cl', 'ch'), 'ecx'), (('edx', 'dx', 'dl', 'dh'), 'edx'),
                    (('esi', 'si'), 'esi'), (('edi', 'di'), 'edi'), (('ebp', 'bp'), 'ebp'), (('esp', 'sp'), 'esp')):
    for n in names: FULL[n] = full

# an instruction kept small: (address, mnemonic, operands, registers written); an operand is ('r', name), ('i', value)
# or ('m', base, has index, displacement, size, written)
listing = {}
def insns(a):
    if a not in listing:
        c = code(a, min(extent_of(a), 0x4000)); out = []
        for i in (md.disasm(c, a) if c else ()):
            ops = []
            for op in i.operands:
                if op.type == X.X86_OP_REG: ops.append(('r', FULL.get(i.reg_name(op.reg))))
                elif op.type == X.X86_OP_IMM: ops.append(('i', op.imm))
                elif op.type == X.X86_OP_MEM:
                    ops.append(('m', FULL.get(i.reg_name(op.mem.base)) if op.mem.base else None, bool(op.mem.index), op.mem.disp, op.size, bool(op.access & capstone.CS_AC_WRITE)))
                else: ops.append(('?',))
            written = tuple({FULL.get(i.reg_name(r)) for r in i.regs_access()[1]} - {None})
            out.append((i.address, i.mnemonic, tuple(ops), written))
        listing[a] = out
    return listing[a]

pops = {}
def callee_pop(a):                     # what the function takes off the stack beyond its return address (ret N)
    if a not in pops:
        n = 0
        for addr, m, ops, w in insns(a):
            if m == 'ret':
                n = ops[0][1] if ops else 0
                break
        pops[a] = n
    return pops[a]

def walk(a, on_insn):
    """straight through the function, esp kept as an offset from its value at entry; a jump target takes the offset
    the jump had"""
    delta = 0; at_target = {}; dead = False; eax = None
    for ins in insns(a):
        addr, m, ops, w = ins
        if addr in at_target: delta = at_target[addr]; dead = False
        if dead: continue
        on_insn(ins, delta)
        if m == 'mov' and len(ops) == 2 and ops[0] == ('r', 'eax') and ops[1][0] == 'i': eax = ops[1][1]
        elif 'eax' in w and m != 'call': eax = None
        if m == 'call' and ops and ops[0][0] == 'i' and ops[0][1] in CHKSTK and eax is not None: delta -= eax      # (a frame of a page or more is taken by __chkstk, its size in eax)
        elif m == 'push': delta -= 4
        elif m == 'pop': delta += 4
        elif m in ('sub', 'add') and len(ops) == 2 and ops[0] == ('r', 'esp') and ops[1][0] == 'i':
            delta += ops[1][1] if m == 'add' else -ops[1][1]
        elif m == 'call':
            if ops and ops[0][0] == 'i': delta += callee_pop(ops[0][1])
        elif m.startswith('j') and ops and ops[0][0] == 'i':
            at_target.setdefault(ops[0][1], delta)
            if m == 'jmp': dead = True
        elif m == 'ret' or m == 'jmp': dead = True

import os
TRACE = None
if os.environ.get('TRACE'):
    x = os.environ['TRACE'].split(':'); TRACE = (int(x[0], 16), x[1] if x[1] in ('ecx', 'edx') else int(x[1]))
writes_memo = {}
def writes(a, param, depth=0):
    """how far past the pointer in `param` ('ecx', 'edx' or a stack argument's number) the function stores"""
    key = (a, param)
    if key in writes_memo: return writes_memo[key]
    writes_memo[key] = 0                                        # (a function that reaches itself)
    alias = {}                                                  # register -> offset from the pointer
    if param in ('ecx', 'edx'): alias[param] = 0
    best = [0]
    pushed = []                                                 # since the last call: what each push put on the stack (an offset from the pointer, or None)
    def step(ins, delta):
        addr, m, ops, written = ins
        if m == 'call' and ops and ops[0][0] == 'i' and ops[0][1] in game and depth < 3 and ops[0][1] != a:
            for k, off in enumerate(reversed(pushed)):          # the pointer handed on as a stack argument
                if off is not None:
                    if TRACE == (a, param) and off + writes(ops[0][1], k, depth + 1) > best[0]: print('    handed on as stack argument %d to %08x at %08x: up to +%d' % (k, ops[0][1], addr, off + writes(ops[0][1], k, depth + 1)))
                    best[0] = max(best[0], off + writes(ops[0][1], k, depth + 1))
        if m == 'call': pushed.clear()
        if m == 'push': pushed.append(alias.get(ops[0][1]) if ops and ops[0][0] == 'r' else None)
        for op in ops:                                          # a store through an alias
            if op[0] == 'm' and op[5] and op[1] in alias and not op[2]:
                if TRACE == (a, param) and alias[op[1]] + op[3] + op[4] > best[0]: print('    store up to +%d at %08x (%s)' % (alias[op[1]] + op[3] + op[4], addr, m))
                best[0] = max(best[0], alias[op[1]] + op[3] + op[4])
        if m in ('call', 'jmp') and ops and ops[0][0] == 'i' and ops[0][1] in game and depth < 3 and ops[0][1] != a:
            for r in ('ecx', 'edx'):
                if r in alias:
                    if TRACE == (a, param) and alias[r] + writes(ops[0][1], r, depth + 1) > best[0]: print('    handed on in %s to %08x at %08x: up to +%d' % (r, ops[0][1], addr, alias[r] + writes(ops[0][1], r, depth + 1)))
                    best[0] = max(best[0], alias[r] + writes(ops[0][1], r, depth + 1))
        new = None
        if m == 'mov' and len(ops) == 2 and ops[0][0] == 'r':
            if ops[1][0] == 'r' and ops[1][1] in alias: new = (ops[0][1], alias[ops[1][1]])
            elif ops[1][0] == 'm' and ops[1][1] == 'esp' and not ops[1][2] and isinstance(param, int) and delta + ops[1][3] == 4 + 4 * param: new = (ops[0][1], 0)
        elif m == 'lea' and len(ops) == 2 and ops[1][0] == 'm' and ops[1][1] in alias and not ops[1][2]:
            new = (ops[0][1], alias[ops[1][1]] + ops[1][3])
        for r in written: alias.pop(r, None)
        if m == 'call':
            for r in ('eax', 'ecx', 'edx'): alias.pop(r, None)
        if new and new[0]: alias[new[0]] = new[1]
    walk(a, step)
    writes_memo[key] = best[0]
    return best[0]

found = []
for a in sorted(game):
    local = {}                                                  # register -> the local's address (offset from entry esp; the return address is at 0)
    pushed = []
    def step(ins, delta):
        addr, m, ops, written = ins
        if m in ('call', 'jmp') and ops and ops[0][0] == 'i' and ops[0][1] in game and ops[0][1] != a:
            t = ops[0][1]
            given = [(r, local[r]) for r in ('ecx', 'edx') if r in local]
            if m == 'call': given += [(k, p) for k, p in enumerate(reversed(pushed)) if p is not None]
            for param, where in given:
                if where >= 0: continue
                w = writes(t, param)
                if where + w > 0: found.append((a, addr, t, param, -where, w))
        if m == 'call': pushed.clear()
        new = None
        if m == 'lea' and len(ops) == 2 and ops[1][0] == 'm' and ops[1][1] == 'esp' and not ops[1][2]: new = (ops[0][1], delta + ops[1][3])
        elif m == 'mov' and len(ops) == 2 and ops[0][0] == 'r' and ops[1][0] == 'r' and ops[1][1] in local: new = (ops[0][1], local[ops[1][1]])
        if m == 'push': pushed.append(local.get(ops[0][1]) if ops and ops[0][0] == 'r' else None)
        for r in written: local.pop(r, None)
        if m == 'call':
            for r in ('eax', 'ecx', 'edx'): local.pop(r, None)
        if new and new[0]: local[new[0]] = new[1]
    walk(a, step)

print('game functions looked at:', len(game), '; calls that hand over a local the callee writes past the frame\'s end:', len(found))
for a, site, t, param, room, w in found:
    print('  %08x %s [%s] at %08x: to %s, argument %s: %d bytes of room, %d written' % (a, game[a][0][:60], game[a][1], site, game[t][0][:60], param, room, w))
