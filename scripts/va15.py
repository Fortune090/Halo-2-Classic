#!/usr/bin/env python3
"""va15.py <v1.0 address>...: the same data address in v1.5 (v15/addrmap15.json: address fields of functions both versions share, by vote)"""
import json, sys
m=json.load(open('/home/claude/v15/addrmap15.json'))
p={a:(b,n) for a,b,n in m['pairs']}
conf={a:c for a,c in m['conflicts']}
for s in sys.argv[1:]:
    a=int(s,16)
    if a in p: print('%x -> %x (%d votes)%s'%(a,p[a][0],p[a][1],'  CONFLICT '+str(conf[a]) if a in conf else ''))
    else:
        lo=max((x for x in p if x<a and x>0x10000),default=None)
        print('%x: not in the map; nearest below %x -> %x (+%x)'%(a,lo,p[lo][0],a-lo) if lo else '%x ?'%a)
