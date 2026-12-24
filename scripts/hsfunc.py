#!/usr/bin/env python3
"""hsfunc.py [index...| sig <types,...>]: the game's script function table (v1.0): index, return type, handler, parameter types"""
import struct, sys
d=open('/home/claude/xbe/default.xbe','rb').read()
base,=struct.unpack_from('<I',d,0x104); nsec,=struct.unpack_from('<I',d,0x11c); sh,=struct.unpack_from('<I',d,0x120)
secs=[struct.unpack_from('<5I',d,sh-base+i*56) for i in range(nsec)]
def off(va):
    for fl,v,vs,ra,rs in secs:
        if v<=va<v+rs: return ra+va-v
def va_of(o):
    for fl,v,vs,ra,rs in secs:
        if ra<=o<ra+rs: return v+o-ra
o=d.find(struct.pack('<I',0x44d998)); tab=va_of(o)-530*4
def entry(i):
    p,=struct.unpack_from('<I',d,off(tab+i*4)); e=off(p)
    if e is None: return None
    rt,fl,ev,z,n=struct.unpack_from('<hhIIh',d,e)
    if not 0<=n<=16: return None
    return rt,fl,ev,list(struct.unpack_from('<%dh'%n,d,e+14))
if __name__=='__main__':
    a=sys.argv[1:]
    if a and a[0]=='sig':
        want=[int(x) for x in a[1].split(',')] if len(a)>1 and a[1] else []
        for i in range(0,1100):
            e=entry(i)
            if e and e[3]==want: print(i,e[0],hex(e[2]),e[3])
    else:
        for i in map(int,a):
            e=entry(i); print(i, e and (e[0],e[1],hex(e[2]),e[3]))
